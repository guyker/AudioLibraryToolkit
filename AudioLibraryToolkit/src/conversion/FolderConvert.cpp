#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "FolderConvert.h"
#include "MediaConversionTask.h"
#include "FFmpegRuntime.h"
#include "MediaConversionAsyncTask.h"
#include "DecodeAnalyzer.h"
#include "FlacMetadata.h"
#include "PlatformUtils.h"
#include "PreservationAudit.h"
#include "DirectoryProgressEstimate.h"
#include "JobJournal.h"
#include "AppSettings.h"

#include <iostream>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <chrono>
#include <fstream>
#include <iterator>
#include <mutex>
#include <thread>
#include "BoundedTaskRunner.h"
#include "rapidjson/document.h"
#include "rapidjson/stringbuffer.h"
#include "rapidjson/writer.h"
#ifdef _WIN32
#include <process.h>
#include <windows.h>
#else
#include <unistd.h>
#endif
#include <set>
#include <map>
#include "CommonUtils.h"
#include "JsonUtils.h"
#include "FFmpeg.h"
#include "FFmpegBuild.h"
#include "MediaInformation.h"
#include "MediaTrack.h"
#include "RunLogging.h"
#include <spdlog/spdlog.h>

using namespace std;

namespace fs = std::filesystem;

namespace
{
constexpr std::string_view pausedAuditType = "PAUSED";
constexpr std::string_view pausedAuditStatus = "paused";

bool samePathComponent(const fs::path& left, const fs::path& right)
{
#ifdef _WIN32
    const auto& leftValue = left.native();
    const auto& rightValue = right.native();
    return CompareStringOrdinal(
        leftValue.c_str(), static_cast<int>(leftValue.size()),
        rightValue.c_str(), static_cast<int>(rightValue.size()), TRUE) == CSTR_EQUAL;
#else
    return left == right;
#endif
}
// Update mode: a destination is current when it is not older than its source. Rename-installed
// outputs are always newer; copied companions may keep the source time, hence >=.
bool isUpToDate(const fs::path& source, const fs::path& target, bool requireSameSize)
{
    std::error_code ec;
    if (!fs::is_regular_file(target, ec) || ec) return false;
    const auto sourceTime = fs::last_write_time(source, ec);
    if (ec) return false;
    const auto targetTime = fs::last_write_time(target, ec);
    if (ec || targetTime < sourceTime) return false;
    if (requireSameSize) {
        const auto sourceSize = fs::file_size(source, ec);
        if (ec) return false;
        const auto targetSize = fs::file_size(target, ec);
        if (ec || sourceSize != targetSize) return false;
    }
    return true;
}

bool captureSnapshot(const fs::path& path, ConversionFileSnapshot& snapshot)
{
    std::error_code ec;
    if (!fs::is_regular_file(path, ec) || ec) return false;
    const auto size = fs::file_size(path, ec);
    if (ec) return false;
    const auto modified = fs::last_write_time(path, ec);
    if (ec) return false;
    snapshot = { static_cast<std::uint64_t>(size), Jobs::FileTimeValue(modified) };
    return true;
}

bool matchesSnapshot(const fs::path& path, const ConversionFileSnapshot& expected)
{
    ConversionFileSnapshot actual;
    return captureSnapshot(path, actual) &&
        actual.sizeBytes == expected.sizeBytes &&
        actual.modifiedTicks == expected.modifiedTicks;
}

bool isSafeRelativeFilePath(const fs::path& path)
{
    if (path.empty() || path == "." || path.is_absolute() || path.has_root_path()) return false;
    for (const auto& component : path) {
        if (component == "..") return false;
    }
    return true;
}

bool isSameOrChildPath(const fs::path& candidate, const fs::path& base)
{
    auto candidatePart = candidate.begin();
    auto basePart = base.begin();
    for (; basePart != base.end(); ++basePart, ++candidatePart) {
        if (candidatePart == candidate.end()) {
            return false;
        }
        if (!samePathComponent(*candidatePart, *basePart)) {
            return false;
        }
    }
    return true;
}

struct CaseInsensitivePathLess
{
    bool operator()(const fs::path& left, const fs::path& right) const
    {
#ifdef _WIN32
        const auto& leftValue = left.native();
        const auto& rightValue = right.native();
        return CompareStringOrdinal(
            leftValue.c_str(), static_cast<int>(leftValue.size()),
            rightValue.c_str(), static_cast<int>(rightValue.size()), TRUE) == CSTR_LESS_THAN;
#else
        return left < right;
#endif
    }
};

constexpr std::string_view temporaryFilenamePrefix = ".afc-convert-";

fs::path makeTemporaryOutputPath(const fs::path& targetPath, std::uint64_t sequence)
{
    const auto timestamp = std::chrono::steady_clock::now().time_since_epoch().count();
#ifdef _WIN32
    const auto processId = _getpid();
#else
    const auto processId = getpid();
#endif
    fs::path filename = fs::path(std::string(temporaryFilenamePrefix) + std::to_string(processId) + "-" +
        std::to_string(timestamp) + "-" + std::to_string(sequence));
    filename += targetPath.extension();
    return targetPath.parent_path() / filename;
}

// MP3 planning probes non-FLAC sources: lossless audio is converted, lossy audio (for example AAC in .m4a)
// follows the lossy-source policy. Returns no value when no audio stream is readable.
std::optional<std::string> sourceAudioCodec(const fs::path& path)
{
    const auto metadata = FFmpeg::GetFFprobeMetadataAPI(path);
    const auto audio = std::find_if(metadata.streams.begin(), metadata.streams.end(),
        [](const Stream& stream) { return stream.codec_type && *stream.codec_type == "audio"; });
    if (audio == metadata.streams.end() || !audio->codec_name) return std::nullopt;
    return *audio->codec_name;
}

bool isConversionTemporaryFile(const fs::path& path)
{
    const auto name = CommonUtils::path_to_utf8(path.filename());
    if (!JsonUtils::caseInsensitiveEquals(
        name.substr(0, temporaryFilenamePrefix.size()).c_str(), temporaryFilenamePrefix.data())) {
        return false;
    }
    auto remaining = std::string_view(name).substr(temporaryFilenamePrefix.size());
    for (int component = 0; component < 3; ++component) {
        if (remaining.empty()) return false;
        const auto digits = remaining.find_first_not_of("0123456789");
        if (digits == 0) return false;
        if (digits == std::string_view::npos) return component == 2;
        if (remaining[digits] != (component == 2 ? '.' : '-')) return false;
        if (component == 2) return true;
        remaining.remove_prefix(digits + 1);
    }
    return false;
}

fs::path anchoredOutputPath(const fs::path& path, const fs::path& outputRoot)
{
#ifdef _WIN32
    if (path.is_absolute()) return PlatformUtils::WindowsLongPath(path);
    return PlatformUtils::WindowsLongPath(outputRoot / path);
#else
    (void)outputRoot;
    return path;
#endif
}

constexpr const char* auditFilename = "conversion-audit.json";
constexpr const char* markerFilename = ".conversion-in-progress";

bool writeTextOutput(const fs::path& target, std::string_view contents, bool overwrite)
{
    const auto temporary = makeTemporaryOutputPath(target, 0);
    std::error_code ec;
    if (fs::exists(temporary, ec) || ec) {
        spdlog::error("Cannot reserve temporary text output: {}", CommonUtils::path_to_utf8(temporary));
        return false;
    }
    const auto cleanup = [&] {
        fs::remove(temporary, ec);
        if (ec) spdlog::warn("Cannot remove incomplete text output: {}", ec.message());
    };
    std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
    stream.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    stream.flush();
    const bool written = static_cast<bool>(stream);
    stream.close();
    if (!written || stream.fail()) {
        spdlog::error("Cannot write text output: {}", CommonUtils::path_to_utf8(temporary));
        cleanup();
        return false;
    }
    std::ifstream verification(temporary, std::ios::binary);
    const std::string actual{ std::istreambuf_iterator<char>(verification), std::istreambuf_iterator<char>() };
    const bool verified = verification && actual == contents;
    verification.close();
    if (!verified) {
        spdlog::error("Text output verification failed: {}", CommonUtils::path_to_utf8(temporary));
        cleanup();
        return false;
    }
    return MediaConversionTask::InstallOutputFile(temporary, target, overwrite);
}

// UTF-8 extended M3U with entries relative to the playlist folder; omitted targets are excluded.
std::string playlistText(const std::vector<PlannedFileConversion>& tracks, const std::set<fs::path>& omitted)
{
    std::string text = "#EXTM3U\n";
    for (const auto& track : tracks) {
        if (omitted.contains(track.target)) continue;
        text += CommonUtils::path_to_utf8(track.target.filename());
        text += '\n';
    }
    return text;
}

struct FileAudit {
    const PlannedFileConversion* file;
    const char* kind;
    std::string status{ "not-attempted" };
    std::string errorType;
    PreservationAudit::Result resources;
    std::optional<ConversionFileSnapshot> sourceSnapshot{};
    std::optional<ConversionFileSnapshot> outputSnapshot{};
};

struct PreviousConversionFile {
    fs::path source;
    fs::path output;
    std::string kind;
    std::string status;
    ConversionFileSnapshot sourceSnapshot;
    ConversionFileSnapshot outputSnapshot;
    std::optional<fs::path> associatedSource;
    std::optional<ConversionFileSnapshot> associatedSourceSnapshot;
};

struct PreviousConversionManifest {
    bool trusted{ false };
    std::string profileFingerprint;
    std::map<fs::path, PreviousConversionFile, CaseInsensitivePathLess> files;
};

enum class PreviousOutputState { Current, Stale, Unverified, ProfileMismatch };

PreviousConversionManifest readPreviousConversionManifest(const fs::path& path,
    const FolderConversionPlan& plan)
{
    PreviousConversionManifest manifest;
    std::ifstream stream(path, std::ios::binary);
    if (!stream.is_open()) return manifest;
    const std::string contents{ std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>() };
    if (stream.bad()) return manifest;

    rapidjson::Document document;
    document.Parse(contents.data(), contents.size());
    if (document.HasParseError() || !document.IsObject() ||
        !document.HasMember("schemaVersion") || !document["schemaVersion"].IsInt() ||
        document["schemaVersion"].GetInt() != 2 ||
        !document.HasMember("source") || !document["source"].IsString() ||
        std::string_view(document["source"].GetString(), document["source"].GetStringLength()) !=
            CommonUtils::path_to_utf8(plan.input) ||
        !document.HasMember("output") || !document["output"].IsString() ||
        std::string_view(document["output"].GetString(), document["output"].GetStringLength()) !=
            CommonUtils::path_to_utf8(plan.output) ||
        !document.HasMember("target") || !document["target"].IsString() ||
        std::string_view(document["target"].GetString(), document["target"].GetStringLength()) !=
            AudioTargetName(plan.options.target) ||
        !document.HasMember("profileFingerprint") || !document["profileFingerprint"].IsString() ||
        !document.HasMember("status") || !document["status"].IsString() ||
        !document.HasMember("files") || !document["files"].IsArray()) {
        spdlog::warn("Existing conversion audit is not a trusted update manifest: '{}'.",
            CommonUtils::path_to_utf8(path));
        return manifest;
    }
    const std::string_view status(document["status"].GetString(), document["status"].GetStringLength());
    if (status != "completed" && status != "completed-with-errors" && status != pausedAuditStatus) {
        spdlog::warn("Existing conversion audit is not a reusable update manifest: '{}'.",
            CommonUtils::path_to_utf8(path));
        return manifest;
    }
    manifest.profileFingerprint.assign(document["profileFingerprint"].GetString(),
        document["profileFingerprint"].GetStringLength());
    if (manifest.profileFingerprint.empty()) return {};

    for (const auto& item : document["files"].GetArray()) {
        if (!item.IsObject() || !item.HasMember("kind") || !item["kind"].IsString() ||
            !item.HasMember("status") || !item["status"].IsString()) continue;
        const std::string_view kind(item["kind"].GetString(), item["kind"].GetStringLength());
        const std::string_view fileStatus(item["status"].GetString(), item["status"].GetStringLength());
        if ((kind != "audio" && kind != "companion") ||
            (fileStatus != "installed" && fileStatus != "up-to-date")) continue;
        if (!item.HasMember("source") || !item["source"].IsString() ||
            !item.HasMember("output") || !item["output"].IsString() ||
            !item.HasMember("sourceSizeBytes") || !item["sourceSizeBytes"].IsUint64() ||
            !item.HasMember("sourceModifiedTicks") || !item["sourceModifiedTicks"].IsInt64() ||
            !item.HasMember("outputSizeBytes") || !item["outputSizeBytes"].IsUint64() ||
            !item.HasMember("outputModifiedTicks") || !item["outputModifiedTicks"].IsInt64()) continue;
        const auto source = CommonUtils::path_from_utf8(item["source"].GetString());
        const auto output = CommonUtils::path_from_utf8(item["output"].GetString());
        if (!isSafeRelativeFilePath(source) || !isSafeRelativeFilePath(output)) continue;
        PreviousConversionFile previous{
            source.lexically_normal(),
            output.lexically_normal(),
            std::string(kind),
            std::string(fileStatus),
            { item["sourceSizeBytes"].GetUint64(), item["sourceModifiedTicks"].GetInt64() },
            { item["outputSizeBytes"].GetUint64(), item["outputModifiedTicks"].GetInt64() },
            std::nullopt,
            std::nullopt
        };
        const bool hasAssociatedSource = item.HasMember("associatedSource") &&
            item["associatedSource"].IsString();
        const bool hasAssociatedSize = item.HasMember("associatedSourceSizeBytes") &&
            item["associatedSourceSizeBytes"].IsUint64();
        const bool hasAssociatedModified = item.HasMember("associatedSourceModifiedTicks") &&
            item["associatedSourceModifiedTicks"].IsInt64();
        if (hasAssociatedSource || hasAssociatedSize || hasAssociatedModified) {
            if (!hasAssociatedSource || !hasAssociatedSize || !hasAssociatedModified) continue;
            auto associated = CommonUtils::path_from_utf8(item["associatedSource"].GetString());
            if (!isSafeRelativeFilePath(associated)) continue;
            previous.associatedSource = associated.lexically_normal();
            previous.associatedSourceSnapshot = ConversionFileSnapshot{
                item["associatedSourceSizeBytes"].GetUint64(),
                item["associatedSourceModifiedTicks"].GetInt64()
            };
        }
        if (!manifest.files.emplace(previous.output, std::move(previous)).second) {
            spdlog::warn("Existing conversion audit has duplicate output entries and cannot be trusted: '{}'.",
                CommonUtils::path_to_utf8(path));
            return {};
        }
    }
    manifest.trusted = true;
    return manifest;
}

PreviousOutputState classifyPreviousOutput(const PreviousConversionManifest& manifest,
    const FolderConversionPlan& plan, const fs::path& source, const fs::path& target,
    std::string_view kind, const ConversionFileSnapshot& sourceSnapshot,
    const std::optional<std::pair<fs::path, ConversionFileSnapshot>>& associatedSource)
{
    if (!manifest.trusted) return PreviousOutputState::Unverified;
    const auto relativeTarget = target.lexically_relative(plan.output).lexically_normal();
    const auto found = manifest.files.find(relativeTarget);
    if (found == manifest.files.end()) return PreviousOutputState::Unverified;
    const auto relativeSource = source.lexically_relative(plan.input).lexically_normal();
    if (found->second.kind != kind || found->second.source != relativeSource) {
        return PreviousOutputState::Unverified;
    }
    if (kind == "audio" && manifest.profileFingerprint != plan.profileFingerprint) {
        return PreviousOutputState::ProfileMismatch;
    }
    if (associatedSource) {
        const auto relativeAssociated =
            associatedSource->first.lexically_relative(plan.input).lexically_normal();
        if (!found->second.associatedSource || !found->second.associatedSourceSnapshot ||
            *found->second.associatedSource != relativeAssociated) {
            return PreviousOutputState::Unverified;
        }
        if (found->second.associatedSourceSnapshot->sizeBytes != associatedSource->second.sizeBytes ||
            found->second.associatedSourceSnapshot->modifiedTicks != associatedSource->second.modifiedTicks ||
            !matchesSnapshot(plan.input / relativeAssociated, *found->second.associatedSourceSnapshot)) {
            return PreviousOutputState::Stale;
        }
    }
    else if (found->second.associatedSource) {
        return PreviousOutputState::Stale;
    }
    if (found->second.sourceSnapshot.sizeBytes != sourceSnapshot.sizeBytes ||
        found->second.sourceSnapshot.modifiedTicks != sourceSnapshot.modifiedTicks ||
        !matchesSnapshot(target, found->second.outputSnapshot)) {
        return PreviousOutputState::Stale;
    }
    return PreviousOutputState::Current;
}

std::string conversionProfileFingerprint(const FolderConversionPlan& plan)
{
    const auto settings = AppSettingsJson::AppSetting();
    if (!settings) return {};
    rapidjson::Document configuration;
    const auto settingsText = settings->toJsonString();
    configuration.Parse(settingsText.c_str(), settingsText.size());
    if (configuration.HasParseError() || !configuration.IsObject()) return {};
    fs::path encoder;
    if (FFmpegRuntime::IsBundledSelection(plan.options.ffmpeg.Executable)) {
        encoder = PlatformUtils::ExecutableDirectory();
#ifdef _WIN32
        encoder /= "ffmpeg.exe";
#else
        encoder /= "ffmpeg";
#endif
    }
    else {
        encoder = CommonUtils::path_from_utf8(
            PlatformUtils::WideToUTF8(std::wstring(plan.options.ffmpeg.Executable)));
    }
    ConversionFileSnapshot encoderSnapshot;
    const bool encoderPresent = !encoder.empty() && captureSnapshot(encoder, encoderSnapshot);

    rapidjson::StringBuffer buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    const auto text = [&](const char* key, std::string_view value) {
        writer.Key(key);
        writer.String(value.data(), static_cast<rapidjson::SizeType>(value.size()));
    };
    writer.StartObject();
    writer.Key("profileSchema"); writer.Int(2);
    text("toolkitVersion", "1.0");
    text("target", AudioTargetKey(plan.options.target));
    writer.Key("mp3Quality"); writer.Int(plan.options.mp3Quality);
    writer.Key("bitrateKbps"); writer.Int(plan.options.bitrate);
    writer.Key("downmixToStereo"); writer.Bool(plan.options.downmixToStereo);
    text("metadataSidecars", MetadataSidecarFormatKey(plan.options.sidecarFormat));
    text("lossySources", LossySourcePolicyName(plan.lossySources));
    text("replayGain", ReplayGainModeName(plan.replayGain));
    writer.Key("splitCueSheets"); writer.Bool(plan.splitCueSheets);
    writer.Key("embedCueSheets"); writer.Bool(plan.embedCueSheets);
    writer.Key("maxArtworkSize"); writer.Int(plan.options.ffmpeg.Mp3.MaxArtworkSize);
    writer.Key("tagIssues"); writer.StartObject();
    for (const auto kind : Mp3TagIssues::AllKinds) {
        const auto action = plan.options.tagIssues.Get(kind);
        if (action == Mp3TagIssues::Action::Unresolved) continue;
        text(Mp3TagIssues::Key(kind), Mp3TagIssues::ActionLabel(kind, action));
    }
    writer.EndObject();
    if (plan.options.flacOverrides) {
        rapidjson::Document overrides;
        overrides.Parse(plan.options.flacOverrides->c_str(), plan.options.flacOverrides->size());
        if (overrides.HasParseError() || !overrides.IsObject()) return {};
        writer.Key("flacOverrides");
        overrides.Accept(writer);
    }
    writer.Key("encoder"); writer.StartObject();
    text("selection", PlatformUtils::WideToUTF8(std::wstring(plan.options.ffmpeg.Executable)));
    text("expectedBuild", AFC_FFMPEG_BUILD);
    text("path", encoder.empty() ? std::string_view{} : CommonUtils::path_to_utf8(encoder));
    writer.Key("present"); writer.Bool(encoderPresent);
    if (encoderPresent) {
        writer.Key("sizeBytes"); writer.Uint64(encoderSnapshot.sizeBytes);
        writer.Key("modifiedTicks"); writer.Int64(encoderSnapshot.modifiedTicks);
    }
    writer.EndObject();
    writer.Key("configuration"); writer.StartObject();
    const auto findSetting = [&](const char* key) -> const rapidjson::Value* {
        if (configuration.HasMember(key)) return &configuration[key];
        for (auto member = configuration.MemberBegin(); member != configuration.MemberEnd(); ++member) {
            if (member->value.IsObject() && member->value.HasMember(key)) return &member->value[key];
        }
        return nullptr;
    };
    for (const auto* key : { "FFmpeg", "MetadataSidecars", "TagIssueResolution", "Playlists",
             "SplitCueSheets", "LossySources", "ReplayGain", "Presets" }) {
        if (const auto* value = findSetting(key)) {
            writer.Key(key);
            value->Accept(writer);
        }
    }
    writer.EndObject();
    writer.EndObject();
    return Jobs::Fingerprint(std::string(buffer.GetString(), buffer.GetSize()));
}

bool writeAudit(const FolderConversionPlan& plan, const fs::path& outputDirectory,
    const fs::path& displayOutput, const std::vector<FileAudit>& files,
    const std::string& errorType)
{
    if (plan.profileFingerprint.empty()) {
        spdlog::error("Cannot write conversion audit without a resolved profile fingerprint.");
        return false;
    }
    rapidjson::StringBuffer buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    const auto text = [&](const char* key, const std::string& value) {
        writer.Key(key);
        writer.String(value.data(), static_cast<rapidjson::SizeType>(value.size()));
    };
    std::size_t installedAudio = 0, installedCompanions = 0, installedPlaylists = 0, failed = 0;
    for (const auto& entry : files) {
        if (entry.status == "installed") {
            const std::string_view kind(entry.kind);
            if (kind == "audio") ++installedAudio;
            else if (kind == "playlist") ++installedPlaylists;
            else ++installedCompanions;
        }
        else if (entry.status == "failed") {
            ++failed;
        }
    }
    writer.StartObject();
    writer.Key("schemaVersion"); writer.Int(2);
    text("source", CommonUtils::path_to_utf8(plan.input));
    text("output", CommonUtils::path_to_utf8(displayOutput));
    text("target", AudioTargetName(plan.options.target));
    text("profileFingerprint", plan.profileFingerprint);
    text("metadataSidecars", MetadataSidecarFormatKey(plan.options.sidecarFormat));
    text("status", errorType == pausedAuditType ? std::string(pausedAuditStatus) :
        !errorType.empty() ? "failed" : failed > 0 ? "completed-with-errors" : "completed");
    text("errorType", errorType == pausedAuditType ? std::string{} : errorType);
    if (!plan.options.job.id.empty()) {
        text("jobId", plan.options.job.id);
        writer.Key("resumed"); writer.Bool(plan.options.job.resume);
        writer.Key("resumedInstalled"); writer.Uint64(plan.resumedInstalled);
        if (!plan.skippedSuspects.empty()) {
            writer.Key("skippedSuspects");
            writer.StartArray();
            for (const auto& source : plan.skippedSuspects) {
                const auto relative = CommonUtils::path_to_utf8(source.lexically_relative(plan.input));
                writer.String(relative.data(), static_cast<rapidjson::SizeType>(relative.size()));
            }
            writer.EndArray();
        }
    }
    writer.Key("updateMode"); writer.Bool(plan.update);
    if (plan.update && plan.options.updateUnverifiedOutputPolicy != UpdateUnverifiedOutputPolicy::Unspecified) {
        text("unverifiedOutputPolicy",
            UpdateUnverifiedOutputPolicyName(plan.options.updateUnverifiedOutputPolicy));
    }
    writer.Key("continueOnError"); writer.Bool(plan.continueOnError);
    writer.Key("parallelJobs"); writer.Uint64(plan.workers);
    writer.Key("playlists"); writer.Bool(plan.playlists);
    if (plan.options.target == AudioTarget::Flac && plan.options.flacOverrides) {
        // Session overrides were validated in PrepareConversion; they describe this run only and are never written to the config.
        rapidjson::Document overrides;
        if (!overrides.Parse(plan.options.flacOverrides->c_str()).HasParseError() && overrides.IsObject()) {
            writer.Key("flacOverrides");
            overrides.Accept(writer);
        }
    }
    if (plan.options.target == AudioTarget::Flac) {
        writer.Key("splitCueSheets"); writer.Bool(plan.splitCueSheets);
        writer.Key("embedCueSheets"); writer.Bool(plan.embedCueSheets);
    }
    if (plan.options.target == AudioTarget::Flac && plan.replayGain != ReplayGainMode::Off) {
        text("replayGain", ReplayGainModeName(plan.replayGain));
    }
    if (IsLossyTarget(plan.options.target)) {
        text("lossySources", LossySourcePolicyName(plan.lossySources));
        text("replayGain", ReplayGainModeName(plan.replayGain));
        writer.Key("splitCueSheets"); writer.Bool(plan.splitCueSheets);
        if (plan.options.target == AudioTarget::Mp3) {
            writer.Key("maxArtworkSize"); writer.Int(plan.options.ffmpeg.Mp3.MaxArtworkSize);
        }
        else {
            writer.Key("bitrateKbps"); writer.Int(plan.options.bitrate);
        }
    }
    writer.Key("counts"); writer.StartObject();
    writer.Key("plannedAudio"); writer.Uint64(plan.audio.size());
    writer.Key("plannedCompanions"); writer.Uint64(plan.companions.size());
    writer.Key("installedAudio"); writer.Uint64(installedAudio);
    writer.Key("installedCompanions"); writer.Uint64(installedCompanions);
    writer.Key("failed"); writer.Uint64(failed);
    writer.Key("upToDateAudio"); writer.Uint64(plan.upToDateAudio.size());
    writer.Key("upToDateCompanions"); writer.Uint64(plan.upToDateCompanions.size());
    writer.Key("unverifiedOutputs"); writer.Uint64(plan.unverifiedOutputs.size());
    writer.Key("keptUnverifiedOutputs"); writer.Uint64(std::count_if(
        plan.auditOnlyFiles.begin(), plan.auditOnlyFiles.end(), [](const ConversionAuditFile& file) {
            return file.status == "kept-unverified";
        }));
    writer.Key("profileMismatches"); writer.Uint64(plan.profileMismatches.size());
    writer.Key("orphanOutputs"); writer.Uint64(plan.orphanOutputs.size());
    writer.Key("plannedPlaylists"); writer.Uint64(plan.playlistFiles.size());
    writer.Key("installedPlaylists"); writer.Uint64(installedPlaylists);
    writer.Key("upToDatePlaylists"); writer.Uint64(plan.upToDatePlaylists.size());
    writer.Key("skippedAudio"); writer.Uint64(plan.skippedAudio.size());
    writer.Key("copiedLossyAudio"); writer.Uint64(plan.lossyCopies.size());
    writer.Key("splitCueImages"); writer.Uint64(plan.splitImages.size());
    writer.Key("embeddedCueSheets"); writer.Uint64(plan.embeddedCueImages.size());
    writer.Key("plannedDirectories"); writer.Uint64(plan.directories.size());
    writer.Key("skippedUnchangedDirectories"); writer.Uint64(plan.skippedDirectories.size());
    writer.Key("skippedByTagIssue"); writer.Uint64(plan.tagIssueSkipped.size());
    writer.EndObject();
    if (IsLossyTarget(plan.options.target)) {
        writer.Key("tagIssueResolutions"); writer.StartObject();
        for (const auto kind : Mp3TagIssues::AllKinds) {
            const auto action = plan.options.tagIssues.Get(kind);
            if (action == Mp3TagIssues::Action::Unresolved) continue;
            text(Mp3TagIssues::Key(kind), Mp3TagIssues::ActionLabel(kind, action));
        }
        writer.EndObject();
        writer.Key("skippedByTagIssue"); writer.StartArray();
        for (const auto& skipped : plan.tagIssueSkipped) {
            const auto path = CommonUtils::path_to_utf8(skipped.lexically_relative(plan.input));
            writer.String(path.data(), static_cast<rapidjson::SizeType>(path.size()));
        }
        writer.EndArray();
    }
    writer.Key("skippedUnchangedDirectories"); writer.StartArray();
    for (const auto& skipped : plan.skippedDirectories) {
        writer.StartObject();
        text("source", CommonUtils::path_to_utf8(skipped.source));
        writer.Key("files"); writer.Uint64(skipped.files);
        writer.Key("audioFiles"); writer.Uint64(skipped.audioFiles);
        writer.EndObject();
    }
    writer.EndArray();
    writer.Key("skippedAudio"); writer.StartArray();
    for (const auto& skipped : plan.skippedAudio) {
        const auto path = CommonUtils::path_to_utf8(skipped.lexically_relative(plan.input));
        writer.String(path.data(), static_cast<rapidjson::SizeType>(path.size()));
    }
    writer.EndArray();
    writer.Key("copiedLossyAudio"); writer.StartArray();
    for (const auto& copied : plan.lossyCopies) {
        const auto path = CommonUtils::path_to_utf8(copied.lexically_relative(plan.input));
        writer.String(path.data(), static_cast<rapidjson::SizeType>(path.size()));
    }
    writer.EndArray();
    writer.Key("upToDate"); writer.StartArray();
    for (const auto* list : { &plan.upToDateAudio, &plan.upToDateCompanions }) {
        for (const auto& current : *list) {
            const auto path = CommonUtils::path_to_utf8(current.lexically_relative(plan.input));
            writer.String(path.data(), static_cast<rapidjson::SizeType>(path.size()));
        }
    }
    writer.EndArray();
    writer.Key("unverifiedOutputs"); writer.StartArray();
    for (const auto& target : plan.unverifiedOutputs) {
        const auto relative = CommonUtils::path_to_utf8(target);
        writer.String(relative.data(), static_cast<rapidjson::SizeType>(relative.size()));
    }
    writer.EndArray();
    writer.Key("profileMismatches"); writer.StartArray();
    for (const auto& target : plan.profileMismatches) {
        const auto relative = CommonUtils::path_to_utf8(target);
        writer.String(relative.data(), static_cast<rapidjson::SizeType>(relative.size()));
    }
    writer.EndArray();
    writer.Key("orphanOutputs"); writer.StartArray();
    for (const auto& output : plan.orphanOutputs) {
        const auto relative = CommonUtils::path_to_utf8(output);
        writer.String(relative.data(), static_cast<rapidjson::SizeType>(relative.size()));
    }
    writer.EndArray();
    writer.Key("files"); writer.StartArray();
    std::set<fs::path, CaseInsensitivePathLess> emittedManifestOutputs;
    for (const auto& entry : files) {
        emittedManifestOutputs.insert(entry.file->target.lexically_relative(plan.output).lexically_normal());
        writer.StartObject();
        text("source", CommonUtils::path_to_utf8(entry.file->source.lexically_relative(plan.input)));
        text("output", CommonUtils::path_to_utf8(entry.file->target.lexically_relative(plan.output)));
        text("kind", entry.kind);
        text("status", entry.status);
        if (!entry.errorType.empty()) {
            text("errorType", entry.errorType);
        }
        const bool audio = std::string_view(entry.kind) == "audio";
        if (audio && !entry.file->segment && plan.options.sidecarFormat != MetadataSidecarFormat::None &&
            FlacMetadata::AppliesTo(entry.file->source, plan.options)) {
            const auto relative = entry.file->target.lexically_relative(plan.output);
            const auto formats = SidecarFormats(plan.options.sidecarFormat);
            text("metadataArchive", CommonUtils::path_to_utf8(FlacMetadata::SidecarPath(relative, formats.front())));
            if (formats.size() > 1) {
                writer.Key("metadataArchives"); writer.StartArray();
                for (const auto concrete : formats) {
                    const auto archive = CommonUtils::path_to_utf8(FlacMetadata::SidecarPath(relative, concrete));
                    writer.String(archive.c_str(), static_cast<rapidjson::SizeType>(archive.size()));
                }
                writer.EndArray();
            }
        }
        writer.Key("preservationChecked"); writer.Bool(!entry.resources.entries.empty());
        writer.Key("preservationPassed"); writer.Bool(!entry.resources.entries.empty() && entry.resources.ok);
        writer.Key("resources"); writer.StartArray();
        for (const auto& resource : entry.resources.entries) {
            writer.StartObject();
            text("status", PreservationAudit::StatusName(resource.status));
            text("resource", resource.resource);
            text("name", resource.name);
            text("detail", resource.detail);
            writer.Key("fatal"); writer.Bool(resource.fatal);
            writer.EndObject();
        }
        writer.EndArray();
        if ((std::string_view(entry.kind) == "audio" || std::string_view(entry.kind) == "companion") &&
            (entry.status == "installed" || entry.status == "up-to-date")) {
            if (!entry.sourceSnapshot || !entry.outputSnapshot) {
                spdlog::error("Cannot record trusted conversion state for '{}'.",
                    CommonUtils::path_to_utf8(entry.file->target));
                return false;
            }
            writer.Key("sourceSizeBytes"); writer.Uint64(entry.sourceSnapshot->sizeBytes);
            writer.Key("sourceModifiedTicks"); writer.Int64(entry.sourceSnapshot->modifiedTicks);
            writer.Key("outputSizeBytes"); writer.Uint64(entry.outputSnapshot->sizeBytes);
            writer.Key("outputModifiedTicks"); writer.Int64(entry.outputSnapshot->modifiedTicks);
            if (!entry.file->associatedSource.empty() && entry.file->associatedSourceSnapshot) {
                text("associatedSource", CommonUtils::path_to_utf8(
                    entry.file->associatedSource.lexically_relative(plan.input)));
                writer.Key("associatedSourceSizeBytes");
                writer.Uint64(entry.file->associatedSourceSnapshot->sizeBytes);
                writer.Key("associatedSourceModifiedTicks");
                writer.Int64(entry.file->associatedSourceSnapshot->modifiedTicks);
            }
        }
        writer.EndObject();
    }
    for (const auto& entry : plan.auditOnlyFiles) {
        emittedManifestOutputs.insert(entry.file.target.lexically_relative(plan.output).lexically_normal());
        writer.StartObject();
        text("source", CommonUtils::path_to_utf8(entry.file.source.lexically_relative(plan.input)));
        text("output", CommonUtils::path_to_utf8(entry.file.target.lexically_relative(plan.output)));
        text("kind", entry.kind);
        text("status", entry.status);
        if (entry.sourceSnapshot && entry.outputSnapshot &&
            (entry.status == "up-to-date" || entry.status == "installed")) {
            writer.Key("sourceSizeBytes"); writer.Uint64(entry.sourceSnapshot->sizeBytes);
            writer.Key("sourceModifiedTicks"); writer.Int64(entry.sourceSnapshot->modifiedTicks);
            writer.Key("outputSizeBytes"); writer.Uint64(entry.outputSnapshot->sizeBytes);
            writer.Key("outputModifiedTicks"); writer.Int64(entry.outputSnapshot->modifiedTicks);
            if (!entry.file.associatedSource.empty() && entry.file.associatedSourceSnapshot) {
                text("associatedSource", CommonUtils::path_to_utf8(
                    entry.file.associatedSource.lexically_relative(plan.input)));
                writer.Key("associatedSourceSizeBytes");
                writer.Uint64(entry.file.associatedSourceSnapshot->sizeBytes);
                writer.Key("associatedSourceModifiedTicks");
                writer.Int64(entry.file.associatedSourceSnapshot->modifiedTicks);
            }
        }
        writer.EndObject();
    }
    for (const auto& entry : plan.retainedManifestFiles) {
        const auto relativeOutput = entry.file.target.lexically_relative(plan.output).lexically_normal();
        if (!emittedManifestOutputs.insert(relativeOutput).second) continue;
        std::error_code ec;
        const auto outputStatus = fs::symlink_status(outputDirectory / relativeOutput, ec);
        if (ec || !fs::is_regular_file(outputStatus)) continue;
        writer.StartObject();
        text("source", CommonUtils::path_to_utf8(entry.file.source.lexically_relative(plan.input)));
        text("output", CommonUtils::path_to_utf8(relativeOutput));
        text("kind", entry.kind);
        text("status", entry.status);
        writer.Key("preservationChecked"); writer.Bool(false);
        writer.Key("preservationPassed"); writer.Bool(false);
        writer.Key("resources"); writer.StartArray(); writer.EndArray();
        if (entry.sourceSnapshot && entry.outputSnapshot) {
            writer.Key("sourceSizeBytes"); writer.Uint64(entry.sourceSnapshot->sizeBytes);
            writer.Key("sourceModifiedTicks"); writer.Int64(entry.sourceSnapshot->modifiedTicks);
            writer.Key("outputSizeBytes"); writer.Uint64(entry.outputSnapshot->sizeBytes);
            writer.Key("outputModifiedTicks"); writer.Int64(entry.outputSnapshot->modifiedTicks);
            if (!entry.file.associatedSource.empty() && entry.file.associatedSourceSnapshot) {
                text("associatedSource", CommonUtils::path_to_utf8(
                    entry.file.associatedSource.lexically_relative(plan.input)));
                writer.Key("associatedSourceSizeBytes");
                writer.Uint64(entry.file.associatedSourceSnapshot->sizeBytes);
                writer.Key("associatedSourceModifiedTicks");
                writer.Int64(entry.file.associatedSourceSnapshot->modifiedTicks);
            }
        }
        writer.EndObject();
    }
    writer.EndArray(); writer.EndObject();
    return writeTextOutput(outputDirectory / auditFilename,
        std::string_view(buffer.GetString(), buffer.GetSize()), true);
}

void logAudit(const PlannedFileConversion& file, const PreservationAudit::Result& audit)
{
    std::size_t differences = 0;
    for (const auto& entry : audit.entries) {
        if (entry.status != PreservationAudit::Status::Preserved &&
            entry.status != PreservationAudit::Status::SourceOnly) {
            ++differences;
            const bool informationalNormalization =
                entry.status == PreservationAudit::Status::Normalized &&
                ((entry.resource == "tag-vendor" && entry.name == "Vorbis vendor") ||
                 (entry.resource == "tags" &&
                  entry.detail == "Generated encoder/vendor or MP4 container/stream metadata differs; informational only."));
            if (informationalNormalization) {
                spdlog::debug("Preservation {} [{} / {}]: {}",
                    PreservationAudit::StatusName(entry.status),
                    entry.resource, entry.name, entry.detail);
            }
            else if (entry.status == PreservationAudit::Status::Normalized && entry.resource == "tags" &&
                (entry.detail == "All observed occurrences match. Container tag-key alias changed; values are unchanged." ||
                 entry.detail.starts_with("Changed by the selected tag-issue resolution ("))) {
                RunLogging::RecordWarning(fmt::format("Preservation {} [{} / {}]: {}",
                    PreservationAudit::StatusName(entry.status),
                    entry.resource, entry.name, entry.detail));
            }
            else {
                spdlog::warn("Preservation {} [{} / {}]: {}",
                    PreservationAudit::StatusName(entry.status),
                    entry.resource, entry.name, entry.detail);
            }
        }
    }
    spdlog::debug("Installed '{}': {} preservation checks, {} differences; see {}.",
        CommonUtils::path_to_utf8(file.target), audit.entries.size(), differences, auditFilename);
}

// Ensure early returns report stopped, not completed, work.
class ScopedPhaseProgress : public RunLogging::PhaseProgress
{
public:
    using PhaseProgress::PhaseProgress;
    ~ScopedPhaseProgress() { Finish(false); }
};
}




int FolderConvert::ScanAudioFiles(ScanInfo& scanInfo, const std::filesystem::path& directory, bool bAsync)
{
    // Recursively process all subdirectories within the specified directory
    std::filesystem::directory_iterator directoryIT;
    try {
        if (PlatformUtils::IsLinkOrReparsePoint(directory)) {
            spdlog::error("ScanAudioFiles: Source directory is a link or reparse point: {}",
                CommonUtils::path_to_utf8(directory));
            return -1;
        }
        if (!fs::exists(directory) || !fs::is_directory(directory)) {
            spdlog::error("Error: Directory does not exist or is not valid: {}",
                CommonUtils::path_to_utf8(directory));
            return -1;
        }

        for (const auto& entry : fs::recursive_directory_iterator(directory)) {
            if (PlatformUtils::IsLinkOrReparsePoint(entry.path())) {
                spdlog::error("ScanAudioFiles: Source contains a link or reparse point: {}",
                    CommonUtils::path_to_utf8(entry.path()));
                return -1;
            }
            if (entry.is_directory()) {
				scanInfo.folders_count++;
            }
            else if (!entry.is_regular_file()) {
                scanInfo.not_regular_file_count++;
            }
            else if (!entry.path().has_extension()) {
                scanInfo.file_with_no_extension_count++;
            }
            else if (!MediaTrack::IsFileConvertable(entry.path())) {
                scanInfo.not_convertable_file_count++;
            }
            else
            {
                scanInfo.convertable_files_size += entry.file_size();
                scanInfo.convertable_file_count += 1;

                scanInfo.mediaList.push_back(entry);
            }
        }
    }
    catch (const fs::filesystem_error& e) {
        spdlog::error("ScanAudioFiles: Filesystem error: {}", e.what());

        return -1;
    }

    return 0;
}

int FolderConvert::ConvertAudioFolderToOutput(
    const fs::path& inputDirectory,
    const fs::path& outputDirectory,
    bool overwrite,
    ConversionOptions options,
    bool autoResolveTagIssues)
{
    FolderConversionPlan plan;
    if (PrepareConversion(inputDirectory, outputDirectory, overwrite, options, plan) != 0) {
        return -1;
    }
    if (!plan.tagIssueFiles.empty()) {
        const auto counts = CountTagIssues(plan);
        Mp3TagIssues::Resolutions resolutions = options.tagIssues;
        bool unresolved = false;
        for (const auto kind : Mp3TagIssues::AllKinds) {
            const auto count = counts[static_cast<std::size_t>(kind)];
            if (count == 0) continue;
            auto action = resolutions.Get(kind);
            if (action == Mp3TagIssues::Action::Unresolved && autoResolveTagIssues) {
                action = Mp3TagIssues::Choices(kind).front().action;
                resolutions.Set(kind, action);
                spdlog::info("Tag issues: {} ({} file(s)): {} [auto].", Mp3TagIssues::Name(kind), count,
                    Mp3TagIssues::ActionLabel(kind, action));
            }
            else if (action == Mp3TagIssues::Action::Unresolved) {
                unresolved = true;
                spdlog::error("Tag issues: {} ({} file(s)). {}", Mp3TagIssues::Name(kind), count,
                    Mp3TagIssues::Explanation(kind));
            }
            else if (action == Mp3TagIssues::Action::Stop) {
                spdlog::error("Tag issue resolution requested a stop. No conversion was started.");
                return -1;
            }
            else {
                bool allowed = false;
                for (const auto& choice : Mp3TagIssues::Choices(kind)) {
                    if (choice.action == action) {
                        allowed = true;
                        break;
                    }
                }
                if (!allowed) {
                    spdlog::error("Unsupported tag issue resolution for {}.", Mp3TagIssues::Name(kind));
                    return -1;
                }
                spdlog::info("Tag issues: {} ({} file(s)): {} [selected].", Mp3TagIssues::Name(kind), count,
                    Mp3TagIssues::ActionLabel(kind, action));
            }
        }
        if (unresolved) {
            std::string details = "Files with tag issues under '" + CommonUtils::path_to_utf8(plan.input) + "':";
            for (const auto& file : plan.tagIssueFiles) {
                details += "\n    " + CommonUtils::path_to_utf8(file.source.lexically_relative(plan.input));
            }
            RunLogging::RecordError(details);
            spdlog::error("No conversion was started. Resolve each detected issue or set "
                "TagIssueResolution to \"auto\" in the configuration.");
            return -1;
        }
        ApplyTagIssueResolutions(plan, resolutions);
    }
    return ExecuteConversion(plan);
}

std::array<std::size_t, Mp3TagIssues::KindCount> FolderConvert::CountTagIssues(const FolderConversionPlan& plan)
{
    std::array<std::size_t, Mp3TagIssues::KindCount> counts{};
    for (const auto& file : plan.tagIssueFiles) {
        for (const auto kind : Mp3TagIssues::AllKinds) {
            if (file.found.Has(kind)) ++counts[static_cast<std::size_t>(kind)];
        }
    }
    return counts;
}

void FolderConvert::ApplyTagIssueResolutions(FolderConversionPlan& plan, const Mp3TagIssues::Resolutions& resolutions)
{
    plan.options.tagIssues = resolutions;
    std::set<fs::path> skipped;
    for (const auto& file : plan.tagIssueFiles) {
        for (const auto kind : Mp3TagIssues::AllKinds) {
            if (file.found.Has(kind) && resolutions.Get(kind) == Mp3TagIssues::Action::SkipFiles) {
                skipped.insert(file.source);
                break;
            }
        }
    }
    if (skipped.empty()) return;

    const auto within = [](const fs::path& path, const fs::path& directory) {
        const auto relative = path.lexically_relative(directory);
        return !relative.empty() && *relative.begin() != "..";
    };
    std::erase_if(plan.audio, [&](const PlannedFileConversion& file) {
        if (!skipped.contains(file.source)) return false;
        plan.tagIssueSkipped.push_back(file.source);
        spdlog::debug("Skipped by tag-issue resolution: '{}'.", CommonUtils::path_to_utf8(file.source));
        return true;
    });
    const auto hasAudio = [&](const fs::path& directory) {
        return std::any_of(plan.audio.begin(), plan.audio.end(),
            [&](const PlannedFileConversion& file) { return within(file.source, directory); }) ||
            std::any_of(plan.lossyCopies.begin(), plan.lossyCopies.end(),
                [&](const fs::path& source) { return within(source, directory); });
    };
    // Drop companions of the highest folder (below the input root) left without planned audio.
    std::set<fs::path> emptied;
    for (const auto& source : plan.tagIssueSkipped) {
        fs::path highest;
        for (auto directory = source.parent_path();
             directory != plan.input && within(directory, plan.input) && !hasAudio(directory);
             directory = directory.parent_path()) {
            highest = directory;
        }
        if (!highest.empty()) emptied.insert(highest);
    }
    std::erase_if(plan.companions, [&](const PlannedFileConversion& file) {
        for (const auto& directory : emptied) {
            if (within(file.source, directory)) {
                spdlog::debug("Companion omitted with its tag-issue-skipped folder: '{}'.",
                    CommonUtils::path_to_utf8(file.source));
                return true;
            }
        }
        return false;
    });
    for (auto& playlist : plan.playlistFiles) {
        std::erase_if(playlist.tracks, [&](const PlannedFileConversion& track) { return skipped.contains(track.source); });
    }
    std::erase_if(plan.playlistFiles, [](const PlannedPlaylist& playlist) { return playlist.tracks.empty(); });
}

int FolderConvert::PrepareConversion(
    const fs::path& inputDirectory, const fs::path& outputDirectory, bool overwrite,
    ConversionOptions options, FolderConversionPlan& plan)
{
    plan = {};
    plan.overwrite = overwrite;
    options.ffmpeg = AppSettingsJson::AppSetting()->FFmpeg;
    if (options.flacOverrides) {
        std::string overrideError;
        if (options.target != AudioTarget::Flac) {
            spdlog::error("FLAC settings apply only to FLAC output.");
            return -1;
        }
        if (!AppSettingsJson::ApplyFlacOverrides(*options.flacOverrides, options.ffmpeg.Flac, overrideError)) {
            spdlog::error("{}", overrideError);
            return -1;
        }
    }
    if (options.mp3Quality == -1) options.mp3Quality = options.ffmpeg.Mp3.VbrQuality;
    if (options.maxArtworkSize) {
        if (*options.maxArtworkSize != 0 && (*options.maxArtworkSize < 64 || *options.maxArtworkSize > 8192)) {
            spdlog::error("Maximum artwork size must be 0 (keep original) or 64-8192 pixels; got {}.",
                *options.maxArtworkSize);
            return -1;
        }
        options.ffmpeg.Mp3.MaxArtworkSize = *options.maxArtworkSize;
    }
    plan.update = options.updateExisting;
    if (plan.update && overwrite) {
        spdlog::error("Update and overwrite cannot be combined: update replaces only outdated destinations.");
        return -1;
    }
    plan.continueOnError = options.continueOnError.value_or(AppSettingsJson::AppSetting()->ContinueOnError);
    plan.maxErrors = plan.continueOnError ? options.maxErrors.value_or(0) : 0;
    plan.playlists = options.playlists.value_or(AppSettingsJson::AppSetting()->Playlists);
    if (!options.lossySources) {
        LossySourcePolicy configured{};
        if (!ParseLossySourcePolicy(AppSettingsJson::AppSetting()->LossySources, configured)) {
            spdlog::error("LossySources must be skip, copy or transcode; got '{}'.",
                AppSettingsJson::AppSetting()->LossySources);
            return -1;
        }
        options.lossySources = configured;
    }
    plan.lossySources = *options.lossySources;
    if (!options.replayGain) {
        ReplayGainMode configured{};
        if (!ParseReplayGainMode(AppSettingsJson::AppSetting()->ReplayGain, configured)) {
            spdlog::error("ReplayGain must be off, track or album; got '{}'.",
                AppSettingsJson::AppSetting()->ReplayGain);
            return -1;
        }
        options.replayGain = configured;
    }
    plan.replayGain = IsLossyTarget(options.target) ? *options.replayGain : ReplayGainMode::Off;
    if (options.target == AudioTarget::Flac) {
        // FLAC recomputes ReplayGain only through the FLAC Tags settings; keep and strip need no measurement.
        const auto& tags = options.ffmpeg.Flac.Tags;
        if (tags.ReplayGain == "track") plan.replayGain = ReplayGainMode::Track;
        else if (tags.ReplayGain == "album") plan.replayGain = ReplayGainMode::Album;
    }
    plan.splitCueSheets = options.target == AudioTarget::Flac
        ? options.splitCueSheets.value_or(options.ffmpeg.Flac.Cue == "split")
        : IsLossyTarget(options.target) &&
            options.splitCueSheets.value_or(AppSettingsJson::AppSetting()->SplitCueSheets);
    plan.embedCueSheets = options.target == AudioTarget::Flac && !plan.splitCueSheets &&
        options.ffmpeg.Flac.Cue == "embed";
    if (options.bitrate != -1 && options.target != AudioTarget::Opus && options.target != AudioTarget::Aac) {
        spdlog::error("A bitrate applies only to Opus and AAC output.");
        return -1;
    }
    if (options.target == AudioTarget::Opus) {
        if (options.bitrate == -1) options.bitrate = options.ffmpeg.Opus.BitrateKbps;
        if (options.bitrate < 6 || options.bitrate > 510) {
            spdlog::error("Opus bitrate must be 6-510 kbit/s; got {}.", options.bitrate);
            return -1;
        }
    }
    else if (options.target == AudioTarget::Aac) {
        if (options.bitrate == -1) options.bitrate = options.ffmpeg.Aac.BitrateKbps;
        if (options.bitrate < 32 || options.bitrate > 512) {
            spdlog::error("AAC bitrate must be 32-512 kbit/s; got {}.", options.bitrate);
            return -1;
        }
    }
    const int jobs = options.jobs >= 0 ? options.jobs : AppSettingsJson::AppSetting()->ParallelJobs;
    if (jobs < 0 || jobs > 16) {
        spdlog::error("Parallel jobs must be 0 (automatic) or 1-16; got {}.", jobs);
        return -1;
    }
    if (jobs > 0) {
        plan.workers = static_cast<std::size_t>(jobs);
    }
    else {
        const auto hardware = std::thread::hardware_concurrency();
        plan.workers = hardware == 0 ? 4 : std::min<std::size_t>(hardware, 8);
    }
    plan.options = options;
    try {
        if (PlatformUtils::IsLinkOrReparsePoint(inputDirectory)) {
            spdlog::error("Conversion source is a link or reparse point: '{}'.",
                CommonUtils::path_to_utf8(inputDirectory));
            return -1;
        }
    }
    catch (const fs::filesystem_error& error) {
        spdlog::error("Cannot inspect conversion source '{}': {}",
            CommonUtils::path_to_utf8(inputDirectory), error.what());
        return -1;
    }
    // Canonical paths are only for safety checks: on Windows they turn mapped drives into
    // UNC paths that may not be reachable, so files are read and written via the given paths.
    std::error_code ec;
    const fs::path inputRoot = fs::absolute(inputDirectory, ec);
    const fs::path input = ec ? fs::path{} : fs::weakly_canonical(inputDirectory, ec);
    if (ec || !fs::is_directory(inputRoot, ec) || ec) {
        spdlog::error("Input is not a readable directory: {}", CommonUtils::path_to_utf8(inputDirectory));
        return -1;
    }

    const fs::path outputRoot = fs::absolute(outputDirectory, ec);
    const fs::path output = ec ? fs::path{} : fs::weakly_canonical(outputDirectory, ec);
    if (ec) {
        spdlog::error("Cannot resolve output directory '{}': {}", CommonUtils::path_to_utf8(outputDirectory), ec.message());
        return -1;
    }
    if (isSameOrChildPath(output, input) || isSameOrChildPath(input, output)) {
        spdlog::error("Output directory must not be the input directory or one of its descendants.");
        return -1;
    }
    plan.input = inputRoot;
    plan.output = outputRoot;
    plan.profileFingerprint = conversionProfileFingerprint(plan);
    if (plan.profileFingerprint.empty()) {
        spdlog::error("Cannot resolve the effective conversion profile fingerprint.");
        return -1;
    }
    const bool resuming = !options.job.id.empty() && options.job.resume;
    const auto previousManifest = (plan.update || resuming)
        ? readPreviousConversionManifest(outputRoot / auditFilename, plan)
        : PreviousConversionManifest{};
    if (previousManifest.trusted) {
        for (const auto& [relative, previous] : previousManifest.files) {
            if (previous.kind == "audio" &&
                previousManifest.profileFingerprint != plan.profileFingerprint) continue;
            ConversionAuditFile retained;
            retained.file.source = inputRoot / previous.source;
            retained.file.target = outputRoot / relative;
            retained.kind = previous.kind;
            retained.status = previous.status;
            retained.sourceSnapshot = previous.sourceSnapshot;
            retained.outputSnapshot = previous.outputSnapshot;
            if (previous.associatedSource) {
                retained.file.associatedSource = inputRoot / *previous.associatedSource;
                retained.file.associatedSourceSnapshot = previous.associatedSourceSnapshot;
            }
            plan.retainedManifestFiles.push_back(std::move(retained));
        }
    }
    std::set<fs::path, CaseInsensitivePathLess> representedManifestOutputs;
    std::optional<Jobs::JournalState> journal;
    if (resuming) {
        journal = Jobs::LoadJournal(options.job.id);
        if (journal->tornTail) {
            spdlog::info("Resume: the last journal entry of job {} was incomplete and is ignored; "
                "its item is converted again.", options.job.id);
        }
    }
    const auto sourceState = [](const fs::path& path) {
        RunLogging::ReportDiagnostic({ "conversion-source-state",
            "Conversion state files were found in the source library. This may be an earlier output selected as input.",
            CommonUtils::path_to_utf8(path),
            { "Check that the selected input is the original source library, not a partial conversion output.",
              "If this is the intended source, inspect the state artifact and move it outside the source yourself before retrying. The application will not modify source files." },
            false });
    };
    for (const auto* reserved : { auditFilename, markerFilename }) {
        const auto sourceArtifact = inputRoot / reserved;
        const bool sourceExists = fs::exists(sourceArtifact, ec);
        if (ec) {
            spdlog::error("Cannot inspect conversion source state '{}': {}",
                CommonUtils::path_to_utf8(sourceArtifact), ec.message());
            return -1;
        }
        if (sourceExists) {
            sourceState(sourceArtifact);
            return -1;
        }
        if (std::string_view(reserved) == markerFilename) {
            const auto marker = outputRoot / reserved;
            const bool markerExists = fs::exists(marker, ec);
            if (ec) {
                spdlog::error("Cannot inspect conversion output state '{}': {}",
                    CommonUtils::path_to_utf8(marker), ec.message());
                return -1;
            }
            if (markerExists && resuming) {
                if (!fs::is_directory(marker, ec) || ec) {
                    spdlog::error("Cannot resume: the conversion output marker is not a directory: '{}'.",
                        CommonUtils::path_to_utf8(marker));
                    return -1;
                }
                const auto canonicalMarker = fs::weakly_canonical(marker, ec);
                if (ec || !isSameOrChildPath(canonicalMarker, output) || isSameOrChildPath(canonicalMarker, input)) {
                    spdlog::error("Unsafe conversion state destination: {}", CommonUtils::path_to_utf8(marker));
                    return -1;
                }
                continue;
            }
            if (!markerExists && resuming) {
                spdlog::error("Cannot resume job {}: the output '{}' is no longer marked in progress "
                    "(it was completed, renamed or cleaned up). Dismiss the job and start a new conversion, "
                    "for example with --update.", options.job.id, CommonUtils::path_to_utf8(outputRoot));
                return -1;
            }
            if (markerExists) {
                std::vector<std::string> steps;
                if (const auto unfinished = Jobs::FindByOutput(outputRoot, "convert")) {
                    steps.push_back("This output belongs to unfinished job " + unfinished->id + " (" +
                        unfinished->status + "). Continue it without losing completed files: AudioLibraryToolkit resume " +
                        unfinished->id + " (menu: Unfinished work).");
                }
                steps.insert(steps.end(), {
                    "If another conversion is running, wait for it to finish. Do not remove its marker.",
                    "Choose a different output root and run a new preview (CLI: --output-dir <new-root>; menu: OutDirectory in the configuration). Existing output will be preserved.",
                    "To reuse this destination after all conversions have stopped, inspect its partial files and audit. Manually archive the affected library folder outside all source libraries, or delete that folder only if its contents are no longer needed. Do not delete the entire output root or only the marker." });
                RunLogging::ReportDiagnostic({ "conversion-output-incomplete",
                    "The conversion output is marked incomplete. A previous run may have stopped or another conversion may still be using it.",
                    CommonUtils::path_to_utf8(marker), std::move(steps), true });
                return -1;
            }
        }
        const auto destination = outputRoot / reserved;
        const auto canonical = fs::weakly_canonical(destination, ec);
        if (ec || !isSameOrChildPath(canonical, output) || isSameOrChildPath(canonical, input)) {
            spdlog::error("Unsafe conversion state destination: {}", CommonUtils::path_to_utf8(destination));
            return -1;
        }
        if (fs::exists(destination, ec)) {
            if (!fs::is_regular_file(destination, ec) || ec) {
                spdlog::error("Conversion state destination is not a regular file: {}", reserved);
                return -1;
            }
            // Update mode rewrites the report of the earlier run; the marker check above already passed.
            // A resumed run rewrites the report of its own earlier session.
            if (!plan.update && !resuming) plan.existingTargets.push_back(destination);
        }
        if (ec) {
            spdlog::error("Cannot inspect conversion state destination: {}", ec.message());
            return -1;
        }
    }

    std::vector<fs::directory_entry> audio;
    std::vector<fs::directory_entry> companions;
    std::set<fs::path> lossyCopySources;
    const bool completeTree = options.target == AudioTarget::Flac;
    // FLAC runs also convert the configured extra lossless extensions (confirmed by a probe) and may drop lossy audio.
    std::set<std::u8string> flacExtraExtensions;
    bool skipLossyAudio = false;
    if (completeTree) {
        for (const auto& extension : options.ffmpeg.Flac.Sources.ExtraFormats) {
            flacExtraExtensions.insert(std::u8string(extension.begin(), extension.end()));
        }
        skipLossyAudio = options.ffmpeg.Flac.Sources.LossySources == "skip";
    }
    // Subtree classification; relative source directories, with the library root as the empty path.
    struct SubtreeCounts { std::size_t files{ 0 }, audioFiles{ 0 }, conversions{ 0 }; };
    std::vector<fs::path> directories;
    std::map<fs::path, SubtreeCounts> subtrees;
    {
        // Other audio formats are excluded only from the MP3 export.
        const std::set<std::u8string> audioExtensions{ u8".mp3", u8".aac", u8".ogg", u8".oga",
            u8".opus", u8".wma", u8".aif", u8".aiff", u8".alac", u8".mp4", u8".mka", u8".ac3",
            u8".m4b", u8".m4p", u8".mp2", u8".mp1", u8".au", u8".snd", u8".aifc", u8".caf",
            u8".tak", u8".tta", u8".shn", u8".amr" };
        const auto count = [&](const fs::path& source, bool isAudio, bool converted) {
            for (auto relative = source.lexically_relative(inputRoot).parent_path();;
                relative = relative.parent_path()) {
                auto& counts = subtrees[relative];
                ++counts.files;
                if (isAudio) ++counts.audioFiles;
                if (converted) ++counts.conversions;
                if (relative.empty()) break;
            }
        };
        try {
            ScopedPhaseProgress discovery("Conversion discovery", std::nullopt, "entries", "audio files", "conversion.discovery");
            CommonUtils::DirectoryProgressEstimate estimate(inputRoot);
            if (estimate.HasEstimate()) discovery.SetEstimatedFraction(0);
            for (auto it = fs::recursive_directory_iterator(inputRoot);
                it != fs::recursive_directory_iterator(); ++it) {
                const auto& entry = *it;
                discovery.Advance();
                if (SourceFolderScope::Excludes(options.excludedFolders, entry.path().lexically_relative(inputRoot))) {
                    it.disable_recursion_pending();
                    continue;
                }
                if (PlatformUtils::IsLinkOrReparsePoint(entry.path())) {
                    spdlog::error("Conversion source contains a link or reparse point: '{}'.",
                        CommonUtils::path_to_utf8(entry.path()));
                    return -1;
                }
                if (entry.path().lexically_relative(inputRoot).parent_path().empty()) {
                    const auto name = CommonUtils::path_to_utf8(entry.path().filename());
                    if (JsonUtils::caseInsensitiveEquals(name.c_str(), auditFilename) ||
                        JsonUtils::caseInsensitiveEquals(name.c_str(), markerFilename)) {
                        sourceState(entry.path());
                        return -1;
                    }
                }
                if (entry.is_directory()) {
                    if (const auto fraction = estimate.Enter(it.depth()))
                        discovery.SetEstimatedFraction(*fraction);
                    const auto relative = entry.path().lexically_relative(inputRoot);
                    if (completeTree) {
                        const auto canonicalDirectory = fs::weakly_canonical(entry.path(), ec);
                        const auto expectedDirectory = input / relative;
                        if (ec ||
                            !isSameOrChildPath(canonicalDirectory, expectedDirectory) ||
                            !isSameOrChildPath(expectedDirectory, canonicalDirectory)) {
                            spdlog::error("Directory links cannot be classified or copied: {}",
                                CommonUtils::path_to_utf8(entry.path()));
                            return -1;
                        }
                    }
                    directories.push_back(relative);
                    continue;
                }
                if (!entry.is_regular_file()) {
                    if (completeTree) {
                        spdlog::error("Cannot preserve unsupported source filesystem entry: {}",
                            CommonUtils::path_to_utf8(entry.path()));
                        return -1;
                    }
                    continue;
                }
                if (isConversionTemporaryFile(entry.path())) {
                    spdlog::error("Conversion source contains a temporary conversion artifact: '{}'. "
                        "It may be incomplete or retained for recovery. Review it and move it outside the source tree, "
                        "or choose a source folder without previous conversion output. No conversion was started.",
                        CommonUtils::path_to_utf8(entry.path()));
                    return -1;
                }
                const auto extension = MediaTrack::FileExtension(entry.path());
                const bool convertible = MediaTrack::IsFileConvertable(entry.path());
                const bool otherAudio = !convertible && audioExtensions.contains(extension);
                if (completeTree) {
                    const bool extraFormat = !convertible && flacExtraExtensions.contains(extension);
                    // Probing costs a process per file, so it is done only when the answer can change the outcome.
                    const bool probe = extraFormat ||
                        (skipLossyAudio && (otherAudio || (convertible && extension == u8".m4a")));
                    const auto codec = probe ? sourceAudioCodec(entry.path()) : std::nullopt;
                    const bool lossy = codec && !IsLosslessAudioCodec(*codec);
                    if (lossy && skipLossyAudio) {
                        plan.skippedAudio.push_back(entry.path());
                        count(entry.path(), true, false);
                    }
                    else if (convertible || (extraFormat && codec && !lossy)) {
                        audio.push_back(entry);
                        discovery.AdvanceSecondary();
                        count(entry.path(), true, true);
                    }
                    else {
                        companions.push_back(entry);
                        count(entry.path(), otherAudio || extraFormat, false);
                    }
                }
                else if (convertible || otherAudio) {
                    // Lossy target: convert FLAC and probed lossless audio; lossy audio follows the policy.
                    const auto codec = extension == u8".flac" ? std::optional<std::string>("flac") :
                        sourceAudioCodec(entry.path());
                    if (codec && IsLosslessAudioCodec(*codec)) {
                        audio.push_back(entry);
                        discovery.AdvanceSecondary();
                        count(entry.path(), true, true);
                    }
                    else if (!codec || plan.lossySources == LossySourcePolicy::Skip) {
                        plan.skippedAudio.push_back(entry.path());
                        count(entry.path(), true, false);
                    }
                    else if (plan.lossySources == LossySourcePolicy::Copy || *codec == AudioTargetCodec(options.target)) {
                        // Same-codec sources are copied, never re-encoded (generation loss without benefit).
                        companions.push_back(entry);
                        lossyCopySources.insert(entry.path());
                        count(entry.path(), true, true);
                    }
                    else {
                        audio.push_back(entry);
                        discovery.AdvanceSecondary();
                        count(entry.path(), true, true);
                    }
                }
                else {
                    companions.push_back(entry);
                    count(entry.path(), false, false);
                }
            }
            discovery.Finish();
        }
        catch (const fs::filesystem_error& error) {
            spdlog::error("Cannot enumerate files and directories: {}", error.what());
            return -1;
        }
    }
    if (audio.empty() && lossyCopySources.empty() && !completeTree && !plan.update) {
        spdlog::warn("No convertible audio files found under '{}'.", CommonUtils::path_to_utf8(inputRoot));
        return 0;
    }
    {
        // Omit the topmost subtrees that contain audio but nothing to convert, so no album folder
        // without conversions appears in the output. Folders without audio stay with their written
        // parent. A FLAC library without conversions writes only its report.
        std::set<fs::path> skippedRoots;
        const auto isSkipped = [&](fs::path relative) {
            for (;; relative = relative.parent_path()) {
                if (skippedRoots.contains(relative)) return true;
                if (relative.empty()) return false;
            }
        };
        const auto root = subtrees[fs::path{}];
        if (root.conversions == 0) {
            skippedRoots.insert(fs::path{});
            plan.skippedDirectories.push_back({ fs::path("."), root.files, root.audioFiles });
        }
        else {
            // Path ordering visits each parent before its descendants.
            std::sort(directories.begin(), directories.end());
            for (const auto& directory : directories) {
                if (isSkipped(directory.parent_path())) continue;
                const auto found = subtrees.find(directory);
                if (found != subtrees.end() && found->second.conversions == 0 && found->second.audioFiles > 0) {
                    skippedRoots.insert(directory);
                    plan.skippedDirectories.push_back({ directory, found->second.files, found->second.audioFiles });
                }
            }
        }
        if (completeTree) {
            plan.directories.push_back(outputRoot);
            for (const auto& directory : directories) {
                if (!isSkipped(directory)) plan.directories.push_back(outputRoot / directory);
            }
        }
        std::erase_if(companions, [&](const fs::directory_entry& entry) {
            return isSkipped(entry.path().lexically_relative(inputRoot).parent_path());
        });
    }

    // Cue sheets: map each single-file album image to its sheet. A split sheet is not copied; an embedded
    // sheet is also kept as a companion file.
    std::map<fs::path, std::pair<fs::path, CueSheet>> cueImages;
    std::map<fs::path, fs::path> embeddedCues;
    if (plan.splitCueSheets || plan.embedCueSheets) {
        const char* const verb = plan.splitCueSheets ? "split" : "embedded";
        std::map<fs::path, std::vector<fs::path>> audioByFolder;
        for (const auto& entry : audio) audioByFolder[entry.path().parent_path()].push_back(entry.path());
        std::map<fs::path, std::vector<std::pair<fs::path, CueSheet>>> sheetsByImage;
        for (const auto& entry : companions) {
            if (MediaTrack::FileExtension(entry.path()) != u8".cue") continue;
            const auto cueName = CommonUtils::path_to_utf8(entry.path());
            CueSheet sheet;
            std::string error;
            if (!CueSheetParser::Parse(entry.path(), sheet, error)) {
                spdlog::warn("Cue sheet not {} ({}): '{}'.", verb, error, cueName);
                continue;
            }
            const auto folder = audioByFolder.find(entry.path().parent_path());
            const auto image = folder == audioByFolder.end() ? std::nullopt :
                CueSheetParser::ResolveAudio(sheet, folder->second);
            if (!image) {
                spdlog::warn("Cue sheet not {}: its audio file '{}' is not a converted file in the same folder: '{}'.",
                    verb, sheet.file, cueName);
                continue;
            }
            sheetsByImage[*image].emplace_back(entry.path(), std::move(sheet));
        }
        for (auto& [image, sheets] : sheetsByImage) {
            if (sheets.size() > 1) {
                spdlog::warn("Cue sheets not {}: {} sheets reference '{}'; it is converted as one file.",
                    verb, sheets.size(), CommonUtils::path_to_utf8(image));
                continue;
            }
            if (plan.splitCueSheets) {
                plan.splitImages.emplace_back(image, sheets.front().first);
                cueImages.emplace(image, std::move(sheets.front()));
            }
            else {
                plan.embeddedCueImages.emplace_back(image, sheets.front().first);
                embeddedCues.emplace(image, sheets.front().first);
            }
        }
        std::erase_if(companions, [&](const fs::directory_entry& entry) {
            return std::any_of(plan.splitImages.begin(), plan.splitImages.end(),
                [&](const auto& split) { return split.second == entry.path(); });
        });
    }

    plan.audio.reserve(audio.size());
    std::set<fs::path, CaseInsensitivePathLess> plannedTargets;
    plannedTargets.insert(fs::weakly_canonical(outputRoot / auditFilename, ec));
    if (!ec) plannedTargets.insert(fs::weakly_canonical(outputRoot / markerFilename, ec));
    if (ec) {
        spdlog::error("Cannot reserve conversion state destinations: {}", ec.message());
        return -1;
    }
    static std::atomic_uint64_t nextTemporaryId{ 0 };
    // existed reports whether the destination is already present (update mode classifies it).
    const auto preflight = [&](const fs::path& target, const fs::path& source, bool& existed) {
        existed = false;
        const fs::path canonicalTarget = fs::weakly_canonical(target, ec);
        if (ec) {
            spdlog::error("Cannot resolve destination: {}", CommonUtils::path_to_utf8(target));
            return false;
        }
        if (!plannedTargets.insert(canonicalTarget).second) {
            plan.collisions.push_back(target);
        }
        const bool exists = fs::exists(target, ec);
        if (ec || (exists && !fs::is_regular_file(target, ec))) {
            spdlog::error("Cannot use destination (non-file or unreadable): {}", CommonUtils::path_to_utf8(target));
            return false;
        }
        existed = exists;
        if (exists && !plan.update && !resuming) {
            plan.existingTargets.push_back(target);
        }
        if (exists && fs::equivalent(source, target, ec)) {
            spdlog::error("Refusing to overwrite a source file: {}", CommonUtils::path_to_utf8(target));
            return false;
        }
        if (ec || !isSameOrChildPath(canonicalTarget, output) ||
            isSameOrChildPath(canonicalTarget, input)) {
            spdlog::error("Unsafe destination: {}", CommonUtils::path_to_utf8(target));
            return false;
        }
        return true;
    };
    // Resume: a destination this job installed and that is unchanged since (and whose source is unchanged).
    // Anything else that exists is replaced: it may be the item that was active when the job stopped.
    const auto journaled = [&](const fs::path& source, const fs::path& target) -> bool {
        if (!journal) return false;
        const auto found = journal->installed.find(Jobs::ItemKey(outputRoot, target));
        if (found == journal->installed.end()) return false;
        std::error_code journalError;
        const auto size = fs::file_size(target, journalError);
        if (journalError || size != found->second.size) return false;
        const auto modified = fs::last_write_time(target, journalError);
        if (journalError || Jobs::FileTimeValue(modified) != found->second.modified) return false;
        const auto sourceModified = fs::last_write_time(source, journalError);
        return !journalError && Jobs::FileTimeValue(sourceModified) == found->second.sourceModified &&
            found->second.source == Jobs::ItemKey(inputRoot, source);
    };
    // Poison-item guard: items in flight when two consecutive sessions died, left out on request.
    const auto isSuspect = [&](const fs::path& target) -> bool {
        return journal && options.job.skipSuspects && journal->suspects.contains(Jobs::ItemKey(outputRoot, target));
    };
    const std::set<std::string> retryItems(options.job.retryItems.begin(), options.job.retryItems.end());
    std::set<std::string> matchedRetryItems;
    const auto selectRetryTarget = [&](const fs::path& target) {
        if (retryItems.empty()) return true;
        const auto key = Jobs::ItemKey(outputRoot, target);
        if (!retryItems.contains(key)) return false;
        matchedRetryItems.insert(key);
        return true;
    };

    ScopedPhaseProgress planning("Conversion planning",
        plan.directories.size() + audio.size() + companions.size(), "destinations", "", "conversion.planning");
    const auto recordAuditOnly = [&](const fs::path& source, const fs::path& target,
        std::string_view kind, std::string_view status, const ConversionFileSnapshot& sourceSnapshot,
        const std::optional<std::pair<fs::path, ConversionFileSnapshot>>& associatedSource) {
        ConversionFileSnapshot outputSnapshot;
        if (!captureSnapshot(target, outputSnapshot)) {
            spdlog::error("Cannot capture output state: '{}'.", CommonUtils::path_to_utf8(target));
            return false;
        }
        PlannedFileConversion current;
        current.source = source;
        current.target = target;
        current.sourceSnapshot = sourceSnapshot;
        if (associatedSource) {
            current.associatedSource = associatedSource->first;
            current.associatedSourceSnapshot = associatedSource->second;
        }
        plan.auditOnlyFiles.push_back({ std::move(current), std::string(kind), std::string(status),
            sourceSnapshot, outputSnapshot });
        return true;
    };
    const auto classifyExisting = [&](const fs::path& source, const fs::path& target,
        std::string_view kind, const ConversionFileSnapshot& sourceSnapshot,
        const std::optional<std::pair<fs::path, ConversionFileSnapshot>>& associatedSource,
        bool& replace, bool forceUnverified = false) {
        const auto relativeTarget = target.lexically_relative(plan.output).lexically_normal();
        representedManifestOutputs.insert(relativeTarget);
        const auto state = forceUnverified ? PreviousOutputState::Unverified :
            classifyPreviousOutput(previousManifest, plan, source, target, kind, sourceSnapshot, associatedSource);
        if (state == PreviousOutputState::Current) {
            if (!recordAuditOnly(source, target, kind, "up-to-date", sourceSnapshot, associatedSource)) return -1;
            return 1;
        }
        if (state == PreviousOutputState::Stale) {
            replace = true;
            return 0;
        }

        plan.unverifiedOutputs.push_back(relativeTarget);
        if (state == PreviousOutputState::ProfileMismatch) {
            plan.profileMismatches.push_back(relativeTarget);
        }
        if (options.updateUnverifiedOutputPolicy == UpdateUnverifiedOutputPolicy::Keep) {
            if (!recordAuditOnly(source, target, kind, "kept-unverified", sourceSnapshot, associatedSource)) return -1;
            return 2;
        }
        replace = true;
        return 0;
    };
    // Playlists: audio destinations grouped by output folder.
    std::map<fs::path, std::vector<PlannedFileConversion>> playlistTracks;
    for (const auto& directory : plan.directories) {
        planning.Advance();
        const auto canonical = fs::weakly_canonical(directory, ec);
        if (ec || !isSameOrChildPath(canonical, output) || isSameOrChildPath(canonical, input)) {
            spdlog::error("Unsafe output directory: {}", CommonUtils::path_to_utf8(directory));
            return -1;
        }
        if (!plannedTargets.insert(canonical).second) plan.collisions.push_back(directory);
        const bool exists = fs::exists(directory, ec);
        if (ec || (exists && !fs::is_directory(directory, ec)) || ec) {
            spdlog::error("Cannot preserve output directory: {}", CommonUtils::path_to_utf8(directory));
            return -1;
        }
    }

    for (const auto& entry : audio) {
        planning.Advance();
        const fs::path source = entry.path();
        ConversionFileSnapshot sourceSnapshot;
        if (!captureSnapshot(source, sourceSnapshot)) {
            spdlog::error("Cannot capture conversion source state: '{}'.", CommonUtils::path_to_utf8(source));
            return -1;
        }
        const fs::path relativePath = source.lexically_relative(inputRoot);
        if (relativePath.empty() || *relativePath.begin() == "..") {
            spdlog::error("Cannot resolve path relative to input directory: {}", CommonUtils::path_to_utf8(source));
            return -1;
        }

        fs::path target = outputRoot / relativePath;
        target.replace_extension(AudioTargetExtension(options.target));
        representedManifestOutputs.insert(target.lexically_relative(plan.output).lexically_normal());
        const fs::path canonicalSource = fs::weakly_canonical(source, ec);
        if (ec) {
            spdlog::error("Cannot resolve source path '{}': {}", CommonUtils::path_to_utf8(source), ec.message());
            return -1;
        }
        const fs::path canonicalTarget = fs::weakly_canonical(target, ec);
        if (ec) {
            spdlog::error("Cannot resolve destination path '{}': {}", CommonUtils::path_to_utf8(target), ec.message());
            return -1;
        }
        if (canonicalSource == canonicalTarget) {
            spdlog::error("Refusing to overwrite a source file: {}", CommonUtils::path_to_utf8(source));
            return -1;
        }
        if (const auto cue = cueImages.find(source); cue != cueImages.end()) {
            const auto& [cuePath, sheet] = cue->second;
            ConversionFileSnapshot cueSnapshot;
            if (!captureSnapshot(cuePath, cueSnapshot)) {
                spdlog::error("Cannot capture cue-sheet state: '{}'.", CommonUtils::path_to_utf8(cuePath));
                return -1;
            }
            const auto segments = CueSheetParser::Segments(sheet, cuePath);
            for (std::size_t index = 0; index < segments.size(); ++index) {
                fs::path trackTarget = target.parent_path() /
                    CommonUtils::path_from_utf8(CueSheetParser::TrackFileStem(sheet, index));
                trackTarget += AudioTargetExtension(options.target);
                representedManifestOutputs.insert(trackTarget.lexically_relative(plan.output).lexically_normal());
                if (plan.playlists) playlistTracks[trackTarget.parent_path()].push_back({ source, trackTarget });
                if (!selectRetryTarget(trackTarget)) continue;
                bool existed = false;
                if (!preflight(trackTarget, source, existed)) return -1;
                bool replace = !retryItems.empty() && existed;
                if (resuming && existed && journaled(source, trackTarget) && isUpToDate(cuePath, trackTarget, false)) {
                    ++plan.resumedInstalled;
                    plan.upToDateAudio.push_back(source);
                    if (!recordAuditOnly(source, trackTarget, "audio", "up-to-date", sourceSnapshot,
                            std::make_pair(cuePath, cueSnapshot))) return -1;
                    continue;
                }
                if (plan.update && existed && retryItems.empty()) {
                    const int existing = classifyExisting(source, trackTarget, "audio", sourceSnapshot,
                        std::make_pair(cuePath, cueSnapshot), replace);
                    if (existing < 0) return -1;
                    if (existing == 1) {
                        plan.upToDateAudio.push_back(source);
                        continue;
                    }
                    if (existing == 2) continue;
                }
                if (resuming && existed) replace = true;
                if (isSuspect(trackTarget)) {
                    plan.skippedSuspects.push_back(source);
                    continue;
                }
                PlannedFileConversion conversion{ source, trackTarget,
                    makeTemporaryOutputPath(trackTarget, ++nextTemporaryId), replace, segments[index] };
                conversion.sourceSnapshot = sourceSnapshot;
                conversion.associatedSource = cuePath;
                conversion.associatedSourceSnapshot = cueSnapshot;
                plan.audio.push_back(std::move(conversion));
            }
            continue;
        }
        const bool wantsSidecar = options.sidecarFormat != MetadataSidecarFormat::None &&
            FlacMetadata::AppliesTo(source, options);
        if (plan.playlists) playlistTracks[target.parent_path()].push_back({ source, target });
        if (!selectRetryTarget(target)) continue;
        bool targetExisted = false, sidecarExisted = false;
        if (!preflight(target, source, targetExisted)) {
            return -1;
        }
        bool sidecarVerified = true;
        for (const auto concrete : SidecarFormats(wantsSidecar ? options.sidecarFormat : MetadataSidecarFormat::None)) {
            const auto sidecarPath = FlacMetadata::SidecarPath(target, concrete);
            bool existed = false;
            if (!preflight(sidecarPath, source, existed)) {
                return -1;
            }
            sidecarExisted = sidecarExisted || existed;
            sidecarVerified = sidecarVerified && existed && FlacMetadata::Verify(source, sidecarPath, concrete);
        }
        const auto embedded = embeddedCues.find(source);
        const fs::path embeddedCue = embedded == embeddedCues.end() ? fs::path{} : embedded->second;
        std::optional<ConversionFileSnapshot> embeddedCueSnapshot;
        if (!embeddedCue.empty()) {
            ConversionFileSnapshot snapshot;
            if (!captureSnapshot(embeddedCue, snapshot)) {
                spdlog::error("Cannot capture embedded cue-sheet state: '{}'.",
                    CommonUtils::path_to_utf8(embeddedCue));
                return -1;
            }
            embeddedCueSnapshot = snapshot;
        }
        bool replace = !retryItems.empty() && (targetExisted || sidecarExisted);
        const bool resumedProfileMatches = previousManifest.trusted &&
            previousManifest.profileFingerprint == plan.profileFingerprint;
        if (resuming && targetExisted && journaled(source, target) &&
            (!options.job.acceptChanges || resumedProfileMatches) &&
            (embeddedCue.empty() || isUpToDate(embeddedCue, target, false)) &&
            sidecarVerified) {
            ++plan.resumedInstalled;
            plan.upToDateAudio.push_back(source);
            if (!recordAuditOnly(source, target, "audio", "up-to-date", sourceSnapshot,
                    embeddedCueSnapshot
                        ? std::optional<std::pair<fs::path, ConversionFileSnapshot>>(
                            std::make_pair(embeddedCue, *embeddedCueSnapshot))
                        : std::nullopt)) return -1;
            continue;
        }
        if (plan.update && resuming && targetExisted && journaled(source, target) && !sidecarVerified) {
            replace = true;
        }
        else if (plan.update && resuming && targetExisted && journaled(source, target) &&
            options.job.acceptChanges && !resumedProfileMatches) {
            replace = true;
        }
        else if (plan.update && retryItems.empty() && (targetExisted || sidecarExisted)) {
            int existing = 0;
            bool sidecarCurrent = sidecarVerified;
            for (const auto concrete : SidecarFormats(wantsSidecar ? options.sidecarFormat : MetadataSidecarFormat::None)) {
                sidecarCurrent = sidecarCurrent && isUpToDate(source, FlacMetadata::SidecarPath(target, concrete), false);
            }
            if (targetExisted) {
                existing = classifyExisting(source, target, "audio", sourceSnapshot,
                    embeddedCueSnapshot
                        ? std::optional<std::pair<fs::path, ConversionFileSnapshot>>(
                            std::make_pair(embeddedCue, *embeddedCueSnapshot))
                        : std::nullopt, replace, !sidecarCurrent);
            }
            if (existing < 0) return -1;
            if (existing == 1) {
                plan.upToDateAudio.push_back(source);
                continue;
            }
            if (existing == 2) continue;
            replace = true;
        }
        if (resuming && (targetExisted || sidecarExisted)) replace = true;
        if (isSuspect(target)) {
            plan.skippedSuspects.push_back(source);
            continue;
        }

        PlannedFileConversion conversion{ source, target,
            makeTemporaryOutputPath(target, ++nextTemporaryId), replace, std::nullopt, embeddedCue };
        conversion.sourceSnapshot = sourceSnapshot;
        conversion.associatedSource = embeddedCue;
        conversion.associatedSourceSnapshot = embeddedCueSnapshot;
        plan.audio.push_back(std::move(conversion));
        if (IsLossyTarget(options.target)) {
            Mp3TagIssues::FlacTagSource tagSource;
            std::string tagError;
            if (PreservationAudit::ReadFlacTagSource(source, tagSource, tagError)) {
                const bool sidecar = options.sidecarFormat != MetadataSidecarFormat::None &&
                    FlacMetadata::AppliesTo(source, options);
                auto found = Mp3TagIssues::Detect(tagSource, sidecar);
                // Computed ReplayGain replaces the source gain tags, so there is nothing to decide.
                if (plan.replayGain != ReplayGainMode::Off) {
                    found.kinds[static_cast<std::size_t>(Mp3TagIssues::Kind::ReplayGain)] = false;
                }
                if (found.Any()) plan.tagIssueFiles.push_back({ source, found });
            }
            else {
                // The conversion audit reports unreadable metadata for this file later.
                spdlog::debug("Tag-issue detection skipped for '{}': {}",
                    CommonUtils::path_to_utf8(source), tagError);
            }
        }
    }
    for (const auto& entry : companions) {
        planning.Advance();
        ConversionFileSnapshot sourceSnapshot;
        if (!captureSnapshot(entry.path(), sourceSnapshot)) {
            spdlog::error("Cannot capture companion source state: '{}'.", CommonUtils::path_to_utf8(entry.path()));
            return -1;
        }
        const auto relative = entry.path().lexically_relative(inputRoot);
        if (relative.empty() || *relative.begin() == "..") {
            spdlog::error("Cannot resolve companion path: {}", CommonUtils::path_to_utf8(entry.path()));
            return -1;
        }
        const auto target = outputRoot / relative;
        representedManifestOutputs.insert(target.lexically_relative(plan.output).lexically_normal());
        const bool lossyCopy = lossyCopySources.contains(entry.path());
        if (lossyCopy && plan.playlists) playlistTracks[target.parent_path()].push_back({ entry.path(), target });
        if (!selectRetryTarget(target)) continue;
        bool targetExisted = false;
        if (!preflight(target, entry.path(), targetExisted)) {
            return -1;
        }
        bool replace = !retryItems.empty() && targetExisted;
        if (resuming && targetExisted && journaled(entry.path(), target)) {
            ++plan.resumedInstalled;
            plan.upToDateCompanions.push_back(entry.path());
            if (!recordAuditOnly(entry.path(), target, "companion", "up-to-date", sourceSnapshot,
                    std::nullopt)) return -1;
            continue;
        }
        if (plan.update && targetExisted && retryItems.empty()) {
            const int existing = classifyExisting(entry.path(), target, "companion", sourceSnapshot,
                std::nullopt, replace);
            if (existing < 0) return -1;
            if (existing == 1) {
                plan.upToDateCompanions.push_back(entry.path());
                continue;
            }
            if (existing == 2) continue;
        }
        if (resuming && targetExisted) replace = true;
        PlannedFileConversion conversion{ entry.path(), target,
            makeTemporaryOutputPath(target, ++nextTemporaryId), replace };
        conversion.sourceSnapshot = sourceSnapshot;
        plan.companions.push_back(std::move(conversion));
        if (lossyCopy) plan.lossyCopies.push_back(entry.path());
    }
    if (previousManifest.trusted) {
        for (const auto& [relative, previous] : previousManifest.files) {
            if (representedManifestOutputs.contains(relative) ||
                SourceFolderScope::Excludes(options.excludedFolders, previous.source)) continue;
            const auto target = plan.output / relative;
            if (fs::is_regular_file(target, ec) && !ec) plan.orphanOutputs.push_back(relative);
            ec.clear();
        }
    }
    for (auto& [folder, tracks] : playlistTracks) {
        std::sort(tracks.begin(), tracks.end(), [](const auto& left, const auto& right) {
            return left.target.filename() < right.target.filename();
        });
        auto name = folder.filename();
        if (name.empty()) name = outputRoot.filename();
        if (name.empty()) name = "playlist";
        fs::path target = folder / name;
        target += ".m3u8";
        if (!selectRetryTarget(target)) continue;
        const auto canonicalTarget = fs::weakly_canonical(target, ec);
        if (ec) {
            spdlog::error("Cannot resolve playlist destination: {}", CommonUtils::path_to_utf8(target));
            return -1;
        }
        if (plannedTargets.contains(canonicalTarget)) {
            spdlog::warn("Playlist not written: '{}' is already a planned destination (for example a copied source playlist).",
                CommonUtils::path_to_utf8(target));
            continue;
        }
        const auto relativeFolder = folder.lexically_relative(outputRoot);
        const fs::path sourceFolder = relativeFolder == "." ? inputRoot : inputRoot / relativeFolder;
        bool existed = false;
        if (!preflight(target, sourceFolder, existed)) return -1;
        bool replace = !retryItems.empty() && existed;
        if ((plan.update || resuming) && existed && retryItems.empty()) {
            std::ifstream current(target, std::ios::binary);
            const std::string contents{ std::istreambuf_iterator<char>(current), std::istreambuf_iterator<char>() };
            if (current.is_open() && contents == playlistText(tracks, {})) {
                plan.upToDatePlaylists.push_back(target);
                continue;
            }
            replace = true;
        }
        plan.playlistFiles.push_back({ { sourceFolder, target,
            makeTemporaryOutputPath(target, ++nextTemporaryId), replace }, std::move(tracks) });
    }
    if (matchedRetryItems.size() != retryItems.size()) {
        for (const auto& item : retryItems) {
            if (!matchedRetryItems.contains(item)) {
                spdlog::error("Cannot retry recorded failed destination '{}': it no longer maps to a source item.",
                    item);
            }
        }
        return -1;
    }
    planning.Finish();
    return 0;
}

bool FolderConvert::ReportDestinationConflicts(const FolderConversionPlan& plan)
{
    const bool existingBlocked = !plan.overwrite && !plan.existingTargets.empty();
    if (!existingBlocked && plan.collisions.empty()) return false;
    if (existingBlocked) {
        spdlog::error("Output folder '{}' already contains {} planned destination(s), possibly from a previous run. "
            "Existing files will not be overwritten. Choose a different OutDirectory/--output-dir, "
            "use convert --update to convert only new or changed files, "
            "or use convert --overwrite only if replacement is intended.",
            CommonUtils::path_to_utf8(plan.output), plan.existingTargets.size());
    }
    if (!plan.collisions.empty()) {
        spdlog::error("{} duplicate destination(s) under '{}': multiple source items map to the same output path. "
            "Rename the conflicting source files or folders; overwrite cannot resolve these conflicts.",
            plan.collisions.size(), CommonUtils::path_to_utf8(plan.output));
    }
    std::string details = "Conversion destination conflicts under '" + CommonUtils::path_to_utf8(plan.output) + "':";
    if (existingBlocked) {
        for (const auto& target : plan.existingTargets) {
            details += "\n    Existing: " + CommonUtils::path_to_utf8(target);
        }
    }
    for (const auto& target : plan.collisions) {
        details += "\n    COLLISION: " + CommonUtils::path_to_utf8(target);
    }
    if (RunLogging::RecordError(details)) {
        spdlog::error("Full conflict paths are in the session log: {}",
            CommonUtils::path_to_utf8(*RunLogging::CurrentLogPath()));
    } else {
        spdlog::error("Detailed conflict paths are unavailable: enable file logging (LogLevel 0-4) "
            "and ensure the session log can be created.");
    }
    return true;
}

int FolderConvert::ExecuteConversion(const FolderConversionPlan& plan, ConversionProgress* progress,
    RunLogging::PhaseProgress* overallProgress)
{
    if (plan.update && !plan.unverifiedOutputs.empty() &&
        plan.options.updateUnverifiedOutputPolicy == UpdateUnverifiedOutputPolicy::Unspecified) {
        spdlog::error("Update found {} unverified output(s). Choose --unverified-output rebuild or keep "
            "before running; no files were changed.", plan.unverifiedOutputs.size());
        return -1;
    }
    if (ReportDestinationConflicts(plan)) {
        spdlog::error("No conversion was started; source files and existing outputs are unchanged.");
        return -1;
    }
    if (progress) progress->actualOutput = plan.output;
    const bool resuming = !plan.options.job.id.empty() && plan.options.job.resume;
    if (plan.audio.empty() && plan.directories.empty() && plan.companions.empty() && plan.playlistFiles.empty() &&
        !resuming) {
        const bool auditOnlyTrusted = std::all_of(
            plan.auditOnlyFiles.begin(), plan.auditOnlyFiles.end(), [](const ConversionAuditFile& file) {
                return file.status == "up-to-date";
            });
        if (plan.update) {
            spdlog::info("Update: all {} destinations are up to date; nothing to convert.",
                plan.upToDateAudio.size() + plan.upToDateCompanions.size() + plan.upToDatePlaylists.size());
            if (progress) progress->upToDate += plan.upToDateAudio.size() + plan.upToDateCompanions.size();
        }
        if (!plan.update || (auditOnlyTrusted && plan.orphanOutputs.empty())) return 0;
    }
    fs::path ffmpegExecutable;
    if (!plan.audio.empty()) {
        const auto settings = AppSettingsJson::AppSetting();
        if (!settings || !FFmpegRuntime::ResolveEncoder(
                plan.options.ffmpeg.Executable, plan.options.target, ffmpegExecutable)) {
            return -1;
        }
    }
    std::vector<FileAudit> files;
    files.reserve(plan.audio.size() + plan.companions.size() + plan.playlistFiles.size());
    for (const auto& file : plan.audio) files.push_back({ &file, "audio" });
    for (const auto& file : plan.companions) files.push_back({ &file, "companion" });
    for (const auto& playlist : plan.playlistFiles) files.push_back({ &playlist.file, "playlist" });
    PlatformUtils::ScopedCurrentDirectory outputDirectory;
    bool owned = false;
    if (!outputDirectory.EnterValidatedDirectory(plan.output, plan.input, true, &owned)) {
        return -1;
    }
    const std::size_t totalFiles = plan.audio.size() + plan.companions.size() + plan.playlistFiles.size();
    spdlog::info("Conversion started: {} audio files, {} companion files, {} unchanged audio folders.",
        plan.audio.size(), plan.companions.size(), plan.skippedDirectories.size());
    std::unique_ptr<ScopedPhaseProgress> localProgress;
    if (!overallProgress) {
        // A resumed job counts its earlier verified installs, so the phase continues the original total.
        localProgress = std::make_unique<ScopedPhaseProgress>("Conversion overall", totalFiles + plan.resumedInstalled,
            "files", "", "conversion.execution");
        localProgress->AddResumed(plan.resumedInstalled);
        overallProgress = localProgress.get();
    }
    const auto outputPath = [&](const fs::path& path) {
        return outputDirectory.ResolvePath(path);
    };
    std::error_code ec;
    fs::path actualOutput = plan.output;
    std::size_t failedFiles = 0; // ContinueOnError: files recorded as failed while the run continued
    // Persistent job state (pause/resume, crash recovery); inactive when the run has no job id.
    Jobs::JobRun jobRun;
    std::optional<Jobs::ScopedJobActivity> activity;
    const auto finish = [&](std::string errorType) {
        bool reportOk = writeAudit(plan, outputPath("."), actualOutput, files, errorType);
        bool markerPresent = fs::exists(outputPath(markerFilename), ec) && !ec;
        if (!reportOk) errorType = "IO";
        if (errorType.empty() && reportOk) {
            if (!outputDirectory.IsAnchored(actualOutput)) {
                spdlog::error("Output directory changed during conversion; retaining its in-progress marker.");
                errorType = "IO";
                actualOutput = outputPath(".");
                reportOk = writeAudit(plan, outputPath("."), actualOutput, files, errorType);
                markerPresent = fs::exists(outputPath(markerFilename), ec) && !ec;
            }
            else {
                const bool failedItems = failedFiles > 0 || !plan.skippedSuspects.empty();
                if (!jobRun.Finished(failedItems ? "failed-items" : "completed")) {
                    spdlog::error("Cannot persist terminal job state; retaining the conversion marker and outputs.");
                    writeAudit(plan, outputPath("."), actualOutput, files, "IO");
                    if (localProgress) localProgress->Finish(false);
                    return -1;
                }
                if (fs::remove(outputPath(markerFilename), ec) && !ec) {
                    overallProgress->SetDetail({});
                    if (progress) progress->failed += failedFiles + plan.skippedSuspects.size();
                    if (failedItems) {
                        // The output is consistent: every installed file is verified and failures are
                        // listed in the audit. An update run can retry them, so the folder keeps its name.
                        if (localProgress) localProgress->Finish(false);
                        if (!plan.skippedSuspects.empty()) {
                            spdlog::error("{} file(s) suspected of stopping earlier sessions were skipped and are "
                                "listed in the audit (skippedSuspects).", plan.skippedSuspects.size());
                        }
                        spdlog::error("Conversion completed with errors: {} of {} files failed; output '{}'; audit '{}'.",
                            failedFiles + plan.skippedSuspects.size(),
                            plan.audio.size() + plan.companions.size() + plan.skippedSuspects.size(),
                            CommonUtils::path_to_utf8(actualOutput),
                            CommonUtils::path_to_utf8(actualOutput / auditFilename));
                        if (!plan.options.job.id.empty()) {
                            spdlog::info("Retry only the failed files later with: AudioLibraryToolkit jobs retry {}",
                                plan.options.job.id);
                        }
                        return 1;
                    }
                    if (localProgress) localProgress->Finish();
                    spdlog::info("Conversion completed: {} audio files converted, {} companion files copied; output '{}'; audit '{}'.",
                        plan.audio.size(), plan.companions.size(),
                        CommonUtils::path_to_utf8(actualOutput),
                        CommonUtils::path_to_utf8(actualOutput / auditFilename));
                    return 0;
                }
                spdlog::error("Cannot clear conversion-in-progress marker: {}", ec.message());
                errorType = "IO";
                reportOk = writeAudit(plan, outputPath("."), actualOutput, files, errorType);
                markerPresent = fs::exists(outputPath(markerFilename), ec) && !ec;
            }
        }
        if (!errorType.empty() && owned) {
            // Close the job's journal and lock inside the marker first: open handles block the rename on Windows.
            jobRun.Abort();
            if (!outputDirectory.IsAnchored(actualOutput)) {
                spdlog::error("Cannot safely rename failed output '{}'; its path changed during execution.",
                    CommonUtils::path_to_utf8(actualOutput));
            }
            else {
                const std::string prefix = errorType == "INCOMPLETE"
                    ? "INCOMPLETE_" : "ERROR_" + errorType + "_";
                fs::path base = actualOutput.parent_path() / fs::path(prefix);
                base += actualOutput.filename().native();
                fs::path renamed = base;
                for (std::size_t suffix = 1;
                     fs::exists(anchoredOutputPath(renamed, plan.output), ec) && !ec; ++suffix) {
                    renamed = base;
                    renamed += "-" + std::to_string(suffix);
                }
                bool renamedOk = false;
                if (!ec) {
                    if (outputDirectory.Restore()) {
                        fs::rename(anchoredOutputPath(actualOutput, plan.output),
                            anchoredOutputPath(renamed, plan.output), ec);
                        renamedOk = !ec;
                    }
                }
                if (!renamedOk) {
                    spdlog::error("Cannot mark failed output folder '{}': {}",
                        CommonUtils::path_to_utf8(actualOutput),
                        ec ? ec.message() : "cannot restore the original working directory");
                }
                else {
                    actualOutput = renamed;
                    if (outputDirectory.EnterValidatedDirectory(actualOutput, plan.input, false)) {
                        reportOk = writeAudit(plan, outputPath("."), actualOutput, files, errorType);
                        markerPresent = fs::exists(outputPath(markerFilename), ec) && !ec;
                        spdlog::error("Incomplete output retained at '{}'.",
                            CommonUtils::path_to_utf8(actualOutput));
                    }
                }
            }
        }
        if (progress) progress->actualOutput = actualOutput;
        if (localProgress) localProgress->Finish(false);
        jobRun.Abort();
        spdlog::error("Conversion failed ({}); output '{}'; in-progress marker {}.",
            errorType, CommonUtils::path_to_utf8(actualOutput),
            markerPresent ? "retained" : "could not be confirmed");
        if (markerPresent && !plan.options.job.id.empty() && actualOutput == plan.output) {
            spdlog::info("After fixing the cause, continue with: AudioLibraryToolkit resume {}", plan.options.job.id);
        }
        return -1;
    };
    // Manual or automatic pause: the audit records the partial state, the marker stays, the job is resumable.
    const auto pause = [&]() {
        const auto reason = Jobs::PauseController::Reason();
        writeAudit(plan, outputPath("."), actualOutput, files, std::string(pausedAuditType));
        if (!jobRun.Paused(reason)) {
            spdlog::error("Cannot persist paused job state; the output marker is retained for recovery.");
            return -1;
        }
        if (progress) progress->failed += failedFiles;
        overallProgress->SetDetail({});
        if (localProgress) localProgress->Finish(false);
        std::size_t installed = 0;
        for (const auto& record : files) installed += record.status == "installed";
        spdlog::warn("Conversion paused ({}): {} of {} files done in this session; output '{}' keeps its "
            "in-progress marker.", reason, installed, files.size(), CommonUtils::path_to_utf8(actualOutput));
        if (reason == "low-disk-space") {
            spdlog::warn("Free space on the output drive is below {} MiB.", Jobs::MinimumFreeBytes / (1024 * 1024));
        }
        else if (reason == "output-unavailable") {
            spdlog::warn("The output folder is no longer reachable; reconnect the drive before resuming.");
        }
        spdlog::info("Resume with: AudioLibraryToolkit resume {}", plan.options.job.id);
        return PausedResult;
    };
    const auto pauseRequested = [&]() {
        return jobRun.Active() && Jobs::PauseController::Requested() != Jobs::PauseScope::None;
    };
    const bool createdMarker = fs::create_directory(outputPath(markerFilename), ec);
    if (!createdMarker) {
        if (ec) {
            spdlog::error("Cannot reserve in-progress marker: {}", ec.message());
            return finish("IO");
        }
        if (!resuming || !fs::is_directory(outputPath(markerFilename), ec) || ec) {
            spdlog::error("Cannot reserve in-progress marker: it already exists "
                "(another active run or an incomplete previous conversion).");
            return -1;
        }
    }
    {
        // The journal and lock live inside the marker, so the job begins once the marker is reserved or
        // adopted; the lock is held before an adopted marker's temporaries are touched.
        std::string jobError;
        const std::size_t upToDate = plan.upToDateAudio.size() + plan.upToDateCompanions.size();
        if (!jobRun.Begin(plan.options.job, "convert", plan.input, plan.output,
                plan.audio.size() + plan.companions.size() + upToDate, upToDate, jobError)) {
            spdlog::error("Cannot start job {}: {}", plan.options.job.id, jobError);
            if (createdMarker) {
                Jobs::RemoveMarkerJobFiles(plan.output / markerFilename);
                fs::remove(outputPath(markerFilename), ec);
            }
            return -1;
        }
        if (jobRun.Active()) activity.emplace();
    }
    if (!createdMarker) {
        // Resume adopts the marker of the interrupted session and discards its abandoned temporaries.
        std::size_t removedTemporaries = 0;
        for (auto it = fs::recursive_directory_iterator(outputPath("."),
                 fs::directory_options::skip_permission_denied, ec);
             !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            std::error_code entryError;
            if (it->is_regular_file(entryError) && !entryError && isConversionTemporaryFile(it->path()) &&
                fs::remove(it->path(), entryError) && !entryError) {
                ++removedTemporaries;
            }
        }
        ec.clear();
        if (removedTemporaries > 0) {
            spdlog::info("Resume: removed {} incomplete temporary file(s) left by the interrupted session.",
                removedTemporaries);
        }
        spdlog::info("Resuming job {}: {} destination(s) already completed and verified, {} remaining.",
            plan.options.job.id, plan.resumedInstalled, plan.audio.size() + plan.companions.size());
    }
    std::size_t current = 0;
    for (const auto& skipped : plan.skippedDirectories) {
        spdlog::debug("Skipped unchanged folder (audio, no conversions): {} ({} files)",
            CommonUtils::path_to_utf8(skipped.source), skipped.files);
    }
    if (!plan.upToDateAudio.empty() || !plan.upToDateCompanions.empty()) {
        spdlog::info("Update: {} audio and {} companion destinations are up to date and kept.",
            plan.upToDateAudio.size(), plan.upToDateCompanions.size());
    }
    if (progress) progress->upToDate += plan.upToDateAudio.size() + plan.upToDateCompanions.size();
    // Shared by audio workers; per-file records are written only by the worker owning the index.
    std::mutex sharedMutex;
    std::atomic_bool stopRequested{ false };
    std::string firstFailure;
    const auto recordFailure = [&](FileAudit& record, const std::string& type) {
        std::lock_guard lock(sharedMutex);
        record.status = "failed";
        record.errorType = type.empty() ? "FAILED" : type;
        RunLogging::EmitDiagnostic({ "conversion-file-failed",
            "Conversion failed (" + record.errorType + ").",
            CommonUtils::path_to_utf8(record.file->source),
            { "Review the source file. Repair can inspect supported FLAC/MP3 files without changing the source." } });
        ++failedFiles;
        if (!plan.continueOnError) {
            if (firstFailure.empty()) firstFailure = record.errorType;
            stopRequested = true;
        }
        else {
            spdlog::error("Conversion failed for '{}' ({}); continuing with the remaining files.",
                CommonUtils::path_to_utf8(record.file->source.lexically_relative(plan.input)), record.errorType);
            if (plan.maxErrors > 0 && failedFiles == plan.maxErrors) {
                spdlog::error("Conversion stopped after {} failed file(s) (error limit).", failedFiles);
                // A job pauses so failed and remaining files continue on resume; otherwise the run fails.
                if (jobRun.Active()) Jobs::PauseController::Request(Jobs::PauseScope::Item, "error-limit");
                else {
                    if (firstFailure.empty()) firstFailure = "LIMIT";
                    stopRequested = true;
                }
            }
        }
    };
    try {
    for (const auto& directory : plan.directories) {
        const fs::path relativeDirectory = directory == plan.output
            ? fs::path(".") : directory.lexically_relative(plan.output);
        if (relativeDirectory.empty() ||
            (!relativeDirectory.empty() && *relativeDirectory.begin() == "..")) {
            spdlog::error("Output directory escaped the anchored library: {}",
                CommonUtils::path_to_utf8(directory));
            return finish("IO");
        }
        fs::create_directories(anchoredOutputPath(relativeDirectory, plan.output), ec);
        if (ec) {
            spdlog::error("Cannot preserve source directory '{}': {}",
                CommonUtils::path_to_utf8(directory), ec.message());
            return finish("IO");
        }
    }
    // Validate and create every audio destination folder before workers start.
    for (const auto& conversion : plan.audio) {
        const auto relativeTarget = conversion.target.lexically_relative(plan.output);
        const auto relativeTemporary = conversion.temporary.lexically_relative(plan.output);
        if (relativeTarget.empty() || relativeTemporary.empty() ||
            *relativeTarget.begin() == ".." || *relativeTemporary.begin() == "..") {
            spdlog::error("Conversion destination escaped the anchored library.");
            return finish("IO");
        }
        if (!relativeTarget.parent_path().empty()) {
            fs::create_directories(anchoredOutputPath(relativeTarget.parent_path(), plan.output), ec);
        }
        if (ec) {
            spdlog::error("Cannot create output directory '{}' for target '{}' under '{}': {}",
                CommonUtils::path_to_utf8(relativeTarget.parent_path()),
                CommonUtils::path_to_utf8(relativeTarget),
                CommonUtils::path_to_utf8(plan.output), ec.message());
            return finish("IO");
        }
    }
    const std::size_t workers = std::max<std::size_t>(1, std::min(plan.workers, plan.audio.size()));
    if (!plan.audio.empty()) {
        spdlog::info("Encoding {} audio files with {} parallel job(s){}.", plan.audio.size(), workers,
            plan.continueOnError ? "; failed files are recorded and skipped" : "");
        if (workers > 1) overallProgress->SetDetail(fmt::format("{} parallel jobs", workers));
    }
    // ReplayGain pre-pass: measure each source folder before encoding so album values are known.
    // Album gain also includes up-to-date tracks of the same folder, which are not rewritten.
    std::vector<std::optional<std::vector<std::pair<std::string, std::string>>>> replayGainTags(plan.audio.size());
    if (plan.replayGain != ReplayGainMode::Off && !plan.audio.empty()) {
        struct FolderMeasurement {
            std::vector<std::size_t> audioIndexes;
            std::vector<fs::path> upToDate;
        };
        std::map<fs::path, FolderMeasurement> folders;
        for (std::size_t index = 0; index < plan.audio.size(); ++index) {
            folders[plan.audio[index].source.parent_path()].audioIndexes.push_back(index);
        }
        if (plan.replayGain == ReplayGainMode::Album) {
            for (const auto& source : plan.upToDateAudio) {
                const auto found = folders.find(source.parent_path());
                if (found != folders.end()) found->second.upToDate.push_back(source);
            }
        }
        std::vector<const std::pair<const fs::path, FolderMeasurement>*> folderList;
        for (const auto& entry : folders) folderList.push_back(&entry);
        spdlog::info("Measuring ReplayGain ({}) for {} audio files in {} folder(s).",
            ReplayGainModeName(plan.replayGain), plan.audio.size(), folderList.size());
        overallProgress->SetDetail("Measuring loudness");
        std::atomic_size_t measuredFolders{ 0 };
        const std::size_t measureWorkers = std::max<std::size_t>(1, std::min(plan.workers, folderList.size()));
        BoundedTaskRunner::ForEach(folderList.size(), measureWorkers, [&](std::size_t folderIndex) {
            if (stopRequested || pauseRequested()) return;
            const auto& [folder, measurement] = *folderList[folderIndex];
            // Each source is decoded once: a split album image serves all its tracks.
            std::map<fs::path, LoudnessMeasurement> measured;
            std::vector<LoudnessMeasurement> tracks(measurement.audioIndexes.size());
            std::string error;
            fs::path failedSource;
            const auto measure = [&](const fs::path& source) -> const LoudnessMeasurement* {
                if (const auto found = measured.find(source); found != measured.end()) return &found->second;
                LoudnessMeasurement whole;
                if (!DecodeAnalyzer::MeasureLoudness(source, whole, error)) {
                    failedSource = source;
                    return nullptr;
                }
                return &measured.emplace(source, std::move(whole)).first->second;
            };
            for (std::size_t track = 0; track < tracks.size(); ++track) {
                const auto& conversion = plan.audio[measurement.audioIndexes[track]];
                const auto* whole = measure(conversion.source);
                if (!whole) break;
                if (!conversion.segment) {
                    tracks[track] = *whole;
                    continue;
                }
                // Gating blocks start every 100 ms and last 400 ms; keep those inside the track.
                const auto& segment = *conversion.segment;
                for (std::size_t block = 0; block < whole->blocks.size(); ++block) {
                    const double start = block * 0.1;
                    if (start + 1e-9 >= segment.start && (!segment.end || start + 0.4 <= *segment.end + 1e-9)) {
                        tracks[track].blocks.push_back(whole->blocks[block]);
                    }
                }
                // The sample peak is known only for the whole image (an upper bound for the track).
                tracks[track].peak = whole->peak;
            }
            std::vector<double> albumBlocks;
            double albumPeak = 0;
            if (error.empty() && plan.replayGain == ReplayGainMode::Album) {
                for (const auto& source : measurement.upToDate) {
                    if (!measure(source)) break;
                }
                for (const auto& [source, whole] : measured) {
                    albumBlocks.insert(albumBlocks.end(), whole.blocks.begin(), whole.blocks.end());
                    albumPeak = std::max(albumPeak, whole.peak);
                }
            }
            if (!error.empty()) {
                spdlog::error("ReplayGain measurement failed for '{}': {}",
                    CommonUtils::path_to_utf8(failedSource.lexically_relative(plan.input)), error);
                for (const auto index : measurement.audioIndexes) {
                    recordFailure(files[index], "REPLAYGAIN");
                    if (plan.continueOnError) overallProgress->Advance();
                }
                return;
            }
            const auto albumLoudness = plan.replayGain == ReplayGainMode::Album
                ? LoudnessMeter::IntegratedLoudness(albumBlocks) : std::nullopt;
            for (std::size_t track = 0; track < tracks.size(); ++track) {
                const auto trackLoudness = LoudnessMeter::IntegratedLoudness(tracks[track].blocks);
                std::vector<std::pair<std::string, std::string>> tags;
                if (plan.options.target == AudioTarget::Opus) {
                    // Opus players read R128 gains (RFC 7845), not REPLAYGAIN_* tags.
                    if (trackLoudness) tags.emplace_back("R128_TRACK_GAIN", ReplayGain::FormatR128Gain(*trackLoudness));
                    if (albumLoudness) tags.emplace_back("R128_ALBUM_GAIN", ReplayGain::FormatR128Gain(*albumLoudness));
                    replayGainTags[measurement.audioIndexes[track]] = std::move(tags);
                    continue;
                }
                if (trackLoudness) {
                    tags.emplace_back("REPLAYGAIN_TRACK_GAIN", ReplayGain::FormatGain(*trackLoudness));
                    tags.emplace_back("REPLAYGAIN_TRACK_PEAK", ReplayGain::FormatPeak(tracks[track].peak));
                }
                if (albumLoudness) {
                    tags.emplace_back("REPLAYGAIN_ALBUM_GAIN", ReplayGain::FormatGain(*albumLoudness));
                    tags.emplace_back("REPLAYGAIN_ALBUM_PEAK", ReplayGain::FormatPeak(albumPeak));
                }
                // An empty list still replaces stale source gain tags (e.g. silent tracks).
                replayGainTags[measurement.audioIndexes[track]] = std::move(tags);
            }
            const auto done = ++measuredFolders;
            overallProgress->SetDetail(fmt::format("Measuring loudness {}/{} folders", done, folderList.size()));
        });
        if (!firstFailure.empty()) return finish(firstFailure);
        if (pauseRequested()) return pause();
    }
    fs::path currentAlbumFolder;
    // Albums (source folders) with an item claimed in this session: an album-scope pause lets them finish.
    std::set<fs::path> startedAlbums;
    // Before claiming an item: false when a pause leaves it for the resumed session.
    const auto mayStart = [&](const fs::path& album) {
        if (!jobRun.Active()) return true;
        if (Jobs::PauseController::Requested() == Jobs::PauseScope::None) {
            Jobs::CheckOutputResources(outputPath("."));
        }
        std::lock_guard lock(sharedMutex);
        const auto scope = Jobs::PauseController::Requested();
        if (scope == Jobs::PauseScope::None) {
            startedAlbums.insert(album);
            return true;
        }
        return scope == Jobs::PauseScope::Album && startedAlbums.contains(album);
    };
    const auto journalItem = [&](const PlannedFileConversion& file, bool failed) {
        if (!jobRun.Active()) return;
        const auto key = Jobs::ItemKey(plan.output, file.target);
        if (failed) {
            jobRun.Log().Failed(key);
        }
        else {
            Jobs::InstalledEntry entry;
            entry.source = Jobs::ItemKey(plan.input, file.source);
            std::error_code statError;
            const auto target = anchoredOutputPath(file.target.lexically_relative(plan.output), plan.output);
            entry.size = fs::file_size(target, statError);
            if (!statError) entry.modified = Jobs::FileTimeValue(fs::last_write_time(target, statError));
            if (!statError) entry.sourceModified = Jobs::FileTimeValue(fs::last_write_time(file.source, statError));
            // Without full evidence the item is simply converted again on resume.
            if (statError) return;
            jobRun.Log().Installed(key, entry);
        }
        jobRun.Progress(key, failed);
    };
    // Split tracks carry no metadata sidecar: the image's archive describes the whole album.
    const auto segmentOptions = [&](const PlannedFileConversion& conversion) {
        auto options = plan.options;
        if (conversion.segment) options.sidecarFormat = MetadataSidecarFormat::None;
        return options;
    };
    BoundedTaskRunner::ForEach(plan.audio.size(), workers, [&](std::size_t index) {
        if (stopRequested) return;
        if (files[index].status == "failed") return;
        if (!mayStart(plan.audio[index].source.parent_path())) return;
        try {
            const auto& conversion = plan.audio[index];
            auto& record = files[index];
            if (jobRun.Active()) jobRun.Log().Started(Jobs::ItemKey(plan.output, conversion.target));
            // Sequential runs announce the folder before encoding; parallel runs announce it with
            // each installation so the log never attributes a file to another worker's folder.
            const auto announceAlbum = [&]() {
                if (plan.options.target != AudioTarget::Flac) return;
                const auto albumFolder = conversion.source.parent_path();
                if (albumFolder != currentAlbumFolder) {
                    currentAlbumFolder = albumFolder;
                    spdlog::info("Processing album folder: {}", CommonUtils::path_to_utf8(currentAlbumFolder));
                }
            };
            if (workers == 1) {
                std::lock_guard lock(sharedMutex);
                announceAlbum();
            }
            const auto relativeTarget = conversion.target.lexically_relative(plan.output);
            const auto relativeTemporary = conversion.temporary.lexically_relative(plan.output);
            auto task = std::make_shared<MediaConversionTask>(
                conversion.source, anchoredOutputPath(relativeTarget, plan.output),
                anchoredOutputPath(relativeTemporary, plan.output),
                plan.overwrite || conversion.replace, segmentOptions(conversion), ffmpegExecutable);
            if (!conversion.sourceSnapshot) {
                spdlog::error("Missing planned snapshot for conversion source '{}'.",
                    CommonUtils::path_to_utf8(conversion.source));
                recordFailure(record, "SOURCE_CHANGED");
                journalItem(conversion, true);
                return;
            }
            {
                std::optional<std::pair<fs::path, ConversionFileSnapshot>> associatedSnapshot;
                if (!conversion.associatedSource.empty()) {
                    if (!conversion.associatedSourceSnapshot) {
                        spdlog::error("Missing planned snapshot for associated source '{}'.",
                            CommonUtils::path_to_utf8(conversion.associatedSource));
                        recordFailure(record, "SOURCE_CHANGED");
                        journalItem(conversion, true);
                        return;
                    }
                    associatedSnapshot = std::make_pair(
                        conversion.associatedSource, *conversion.associatedSourceSnapshot);
                }
                task->SetExpectedSourceSnapshots(*conversion.sourceSnapshot, std::move(associatedSnapshot));
            }
            if (conversion.segment) task->SetSegment(*conversion.segment);
            if (!conversion.embeddedCue.empty()) task->SetEmbeddedCue(conversion.embeddedCue);
            if (replayGainTags[index]) task->SetReplayGain(*replayGainTags[index]);
            const std::size_t trackNumber = index + 1;
            const auto trackLabel = fmt::format("Track {}/{} ", trackNumber, plan.audio.size());
            const auto trackName = CommonUtils::path_to_utf8(conversion.source.lexically_relative(plan.input));
            const auto report = [&](RunLogging::ProgressItem item) {
                if (workers > 1) overallProgress->SetSharedItem(std::move(item));
                else overallProgress->SetItem(std::move(item));
            };
            task->SetProgressCallback([&](std::optional<double> fraction, std::string_view stage) {
                if (workers == 1) {
                    std::string detail = trackLabel;
                    if (fraction) {
                        const auto percent = static_cast<std::size_t>(*fraction * 100);
                        detail += "[" + CommonUtils::get_raw_progress_bar(100, percent, 10) +
                            "] " + std::to_string(percent) + "%";
                    }
                    else detail += stage;
                    overallProgress->SetDetail(detail + " - " + trackName);
                }
                report({ trackName, std::string(stage), trackNumber, plan.audio.size(), fraction });
            });
            const int run = task->Run();
            record.resources = task->GetPreservationAudit();
            if (run != 0) {
                recordFailure(record, task->GetFailureType());
                journalItem(conversion, true);
                if (plan.continueOnError) overallProgress->Advance();
                return;
            }
            record.status = "audited";
            if (workers == 1) overallProgress->SetDetail(trackLabel + "Installing - " + trackName);
            report({ trackName, "Installing", trackNumber, plan.audio.size(), std::nullopt });
            if (task->PostRun() != 0) {
                recordFailure(record, task->GetFailureType());
                journalItem(conversion, true);
                if (plan.continueOnError) overallProgress->Advance();
                return;
            }
            ConversionFileSnapshot outputSnapshot;
            if (!matchesSnapshot(conversion.source, *conversion.sourceSnapshot) ||
                (conversion.associatedSourceSnapshot &&
                    !matchesSnapshot(conversion.associatedSource, *conversion.associatedSourceSnapshot)) ||
                !captureSnapshot(anchoredOutputPath(relativeTarget, plan.output), outputSnapshot)) {
                recordFailure(record, "SOURCE_CHANGED");
                journalItem(conversion, true);
                if (plan.continueOnError) overallProgress->Advance();
                return;
            }
            record.sourceSnapshot = conversion.sourceSnapshot;
            record.outputSnapshot = outputSnapshot;
            record.status = "installed";
            journalItem(conversion, false);
            PlannedFileConversion relativeConversion = conversion;
            relativeConversion.target = relativeTarget;
            {
                std::lock_guard lock(sharedMutex);
                if (workers > 1) announceAlbum();
                logAudit(relativeConversion, record.resources);
                if (progress) ++progress->converted;
            }
            overallProgress->Advance();
        }
        catch (...) {
            stopRequested = true;
            throw;
        }
    });
    current = plan.audio.size();
    if (!firstFailure.empty()) return finish(firstFailure);

    if (plan.options.target == AudioTarget::Flac && !plan.companions.empty()) {
        spdlog::info("Audio conversion finished; copying {} unchanged files.", plan.companions.size());
    }
    for (const auto& copy : plan.companions) {
        auto& record = files[current++];
        // Companions of albums started in this session still complete under an album-scope pause.
        if (!mayStart(copy.source.parent_path())) continue;
        const auto companionName = CommonUtils::path_to_utf8(copy.source.lexically_relative(plan.input));
        overallProgress->SetDetail("Copying companions - " + companionName);
        overallProgress->SetItem({ companionName, "Copying companion", std::nullopt, std::nullopt, std::nullopt });
        if (jobRun.Active()) jobRun.Log().Started(Jobs::ItemKey(plan.output, copy.target));
        record.status = "failed";
        ec.clear();
        const auto relativeTarget = copy.target.lexically_relative(plan.output);
        const auto relativeTemporary = copy.temporary.lexically_relative(plan.output);
        if (relativeTarget.empty() || relativeTemporary.empty() ||
            *relativeTarget.begin() == ".." || *relativeTemporary.begin() == "..") {
            spdlog::error("Companion destination escaped the anchored library.");
            return finish("IO");
        }
        if (!relativeTarget.parent_path().empty()) {
            fs::create_directories(anchoredOutputPath(relativeTarget.parent_path(), plan.output), ec);
        }
        if (ec) {
            spdlog::error("Cannot create companion directory: {}", ec.message());
            return finish("IO");
        }
        if (fs::exists(anchoredOutputPath(relativeTemporary, plan.output), ec) || ec) {
            spdlog::error("Cannot reserve companion temporary path: {}",
                CommonUtils::path_to_utf8(relativeTemporary));
            return finish("IO");
        }
        // Per-file copy failures honour ContinueOnError; structural failures above always stop.
        const auto failCopy = [&](const std::string& type) {
            recordFailure(record, type);
            journalItem(copy, true);
            if (plan.continueOnError) overallProgress->Advance();
            return !firstFailure.empty();
        };
        if (!fs::copy_file(copy.source, anchoredOutputPath(relativeTemporary, plan.output),
                fs::copy_options::none, ec)) {
            spdlog::error("Cannot copy companion '{}': {}",
                CommonUtils::path_to_utf8(copy.source), ec.message());
            std::error_code cleanupError;
            fs::remove(anchoredOutputPath(relativeTemporary, plan.output), cleanupError);
            if (cleanupError) {
                spdlog::warn("Cannot clean temporary companion '{}': {}",
                    CommonUtils::path_to_utf8(relativeTemporary), cleanupError.message());
            }
            if (failCopy("COPY")) return finish(firstFailure);
            continue;
        }
        if (!PreservationAudit::VerifyCopy(
                copy.source, anchoredOutputPath(relativeTemporary, plan.output))) {
            fs::remove(anchoredOutputPath(relativeTemporary, plan.output), ec);
            if (ec) spdlog::warn("Cannot remove unverified companion: {}", ec.message());
            if (failCopy("COPY")) return finish(firstFailure);
            continue;
        }
        if (!copy.sourceSnapshot || !matchesSnapshot(copy.source, *copy.sourceSnapshot)) {
            spdlog::error("Companion source changed after planning; refusing to install '{}'.",
                CommonUtils::path_to_utf8(copy.source));
            fs::remove(anchoredOutputPath(relativeTemporary, plan.output), ec);
            if (failCopy("SOURCE_CHANGED")) return finish(firstFailure);
            continue;
        }
        if (!MediaConversionTask::InstallOutputFile(
                anchoredOutputPath(relativeTemporary, plan.output),
                anchoredOutputPath(relativeTarget, plan.output), plan.overwrite || copy.replace)) {
            spdlog::error("Companion copy remains recoverable at '{}'.",
                CommonUtils::path_to_utf8(relativeTemporary));
            if (failCopy("IO")) return finish(firstFailure);
            continue;
        }
        ConversionFileSnapshot outputSnapshot;
        if (!matchesSnapshot(copy.source, *copy.sourceSnapshot) ||
            !captureSnapshot(anchoredOutputPath(relativeTarget, plan.output), outputSnapshot)) {
            if (failCopy("SOURCE_CHANGED")) return finish(firstFailure);
            continue;
        }
        record.sourceSnapshot = copy.sourceSnapshot;
        record.outputSnapshot = outputSnapshot;
        record.status = "installed";
        journalItem(copy, false);
        record.resources.entries.push_back({ PreservationAudit::Status::Preserved,
            "companion", "bytes", "Source and temporary copy matched byte-for-byte before installation.", false });
        if (progress) {
            ++progress->copied;
        }
        spdlog::debug("Copied {}file unchanged: {}",
            IsLossyTarget(plan.options.target) ? "companion " : "",
            CommonUtils::path_to_utf8(relativeTarget));
        overallProgress->Advance();
    }

    if (pauseRequested()) {
        const auto unfinished = std::any_of(files.begin(), files.begin() + current,
            [](const FileAudit& record) { return record.status == "not-attempted"; });
        // When everything already finished, the run completes instead of pausing.
        if (unfinished) return pause();
    }

    // Playlists list the destinations that exist after this run; failed audio is omitted.
    std::set<fs::path> failedTargets;
    for (std::size_t index = 0; index < plan.audio.size(); ++index) {
        if (files[index].status == "failed") failedTargets.insert(plan.audio[index].target);
    }
    for (std::size_t index = 0; index < plan.companions.size(); ++index) {
        if (files[plan.audio.size() + index].status == "failed") failedTargets.insert(plan.companions[index].target);
    }
    for (const auto& playlist : plan.playlistFiles) {
        auto& record = files[current++];
        const auto relativeTarget = playlist.file.target.lexically_relative(plan.output);
        if (relativeTarget.empty() || *relativeTarget.begin() == "..") {
            spdlog::error("Playlist destination escaped the anchored library.");
            return finish("IO");
        }
        const auto contents = playlistText(playlist.tracks, failedTargets);
        if (contents == "#EXTM3U\n") {
            record.status = "skipped";
            spdlog::warn("Playlist not written; no audio in its folder converted: {}",
                CommonUtils::path_to_utf8(relativeTarget));
            overallProgress->Advance();
            continue;
        }
        if (!writeTextOutput(anchoredOutputPath(relativeTarget, plan.output), contents,
                plan.overwrite || playlist.file.replace)) {
            recordFailure(record, "IO");
            if (!firstFailure.empty()) return finish(firstFailure);
            overallProgress->Advance();
            continue;
        }
        record.status = "installed";
        record.resources.entries.push_back({ PreservationAudit::Status::Preserved,
            "playlist", "contents", "Playlist contents matched after writing, before installation.", false });
        spdlog::debug("Wrote playlist: {}", CommonUtils::path_to_utf8(relativeTarget));
        overallProgress->Advance();
    }

    }
    catch (const fs::filesystem_error& error) {
        spdlog::error("Conversion filesystem failure: {}", error.what());
        return finish("IO");
    }
    catch (const std::exception& error) {
        spdlog::error("Conversion interrupted: {}", error.what());
        return finish("INCOMPLETE");
    }
    overallProgress->SetDetail(localProgress ? "" : "Verifying installed outputs");
    if (localProgress) localProgress->Finish();
    ScopedPhaseProgress finalization("Conversion final verification", files.size(),
        "outputs verified", "", "conversion.finalization");
    for (auto& record : files) {
        if ((plan.continueOnError && record.status == "failed") || record.status == "skipped") {
            finalization.Advance();
            continue;
        }
        const auto relativeTarget = record.file->target.lexically_relative(plan.output);
        if (record.status != "installed" ||
            !fs::is_regular_file(anchoredOutputPath(relativeTarget, plan.output), ec) || ec) {
            spdlog::error("Expected installed output is missing: {}", CommonUtils::path_to_utf8(record.file->target));
            return finish("INCOMPLETE");
        }
        if (std::string_view(record.kind) == "audio" && !record.file->segment &&
            plan.options.sidecarFormat != MetadataSidecarFormat::None &&
            FlacMetadata::AppliesTo(record.file->source, plan.options)) {
            for (const auto concrete : SidecarFormats(plan.options.sidecarFormat)) {
                const auto sidecar = anchoredOutputPath(FlacMetadata::SidecarPath(relativeTarget, concrete), plan.output);
                if (!FlacMetadata::Verify(record.file->source, sidecar, concrete)) {
                    record.resources.ok = false;
                    record.resources.entries.push_back({ PreservationAudit::Status::MissingOrChanged,
                        "metadata-archive", "installed archive", "Final installed archive verification failed.", true });
                    return finish("PRESERVATION");
                }
            }
        }
        finalization.Advance();
    }
    for (const auto& directory : plan.directories) {
        const fs::path relativeDirectory = directory == plan.output
            ? fs::path(".") : directory.lexically_relative(plan.output);
        if (!fs::is_directory(anchoredOutputPath(relativeDirectory, plan.output), ec) || ec) {
            spdlog::error("Expected output directory is missing: {}", CommonUtils::path_to_utf8(directory));
            return finish("INCOMPLETE");
        }
    }
    const auto result = finish({});
    finalization.Finish(result == 0);
    return result;
}


int FolderConvert::ConverAudioFolder(const std::filesystem::path& directory, const ScanInfo scanInfo, bool bAsync)
{
    std::vector<std::shared_ptr<MediaConversionTask>> tasksVector;

    for (const fs::directory_entry& entry : fs::directory_iterator(directory)) {
        if (entry.is_directory()) {
            int ret = ConverAudioFolder(entry.path(), scanInfo, bAsync);
            if (ret == -1) {
                spdlog::error("***ERROR*** returned from ConverAudioFiles");
                return -1;
            }
        }
    }


    for (const fs::directory_entry& entry : fs::directory_iterator(directory)) {

        if (entry.is_regular_file() && entry.path().has_extension())
        {
            if (entry.path().has_extension() && MediaTrack::IsFileConvertable(entry.path())) {

                fs::path targetPath = entry.path();
                targetPath.replace_extension(GetTargetFileType());

                fs::path targetTMPPath = entry.path();
                fs::path targetTMPFileName = targetTMPPath.stem() += fs::path{ "_TMP" };
                targetTMPPath.replace_filename(targetTMPFileName);
                targetTMPPath += GetTargetFileType();

                //     fs::path targetTMPPath = _TMPDirectory += entry.path().stem() += fs::path{ "_TMP" } += fs::path{ _TargetFileType };

                std::shared_ptr<MediaConversionTask> pTask = bAsync ? std::make_shared<MediaConversionAsyncTask>(entry.path(), targetPath, targetTMPPath) : std::make_shared<MediaConversionTask>(entry.path(), targetPath, targetTMPPath);
                tasksVector.push_back(pTask);
            }
            else
            {
                
                spdlog::warn("---Skipping: {}", CommonUtils::utf8string_to_string(entry.path().u8string()));
            }
        }
        else {
            if (entry.is_directory()) {
				//spdlog::info("Skipped directory: {}", CommonUtils::utf8string_to_string(entry.path().u8string()));
            }
            else
            {
                spdlog::error("***Unknown entry: {}", CommonUtils::utf8string_to_string(entry.path().u8string()));
            }
        }
    }

    //process all files in current directory
    int processStatus{ 0 };
    std::for_each(tasksVector.begin(), tasksVector.end(), [](auto& f) {
        f->Run();
        if (f->GetStatus() == -1)

        {



        }

        });

    std::for_each(tasksVector.begin(), tasksVector.end(), [](auto& f) { f->PostRun(); });


    for (auto& item : tasksVector)
    {
        if (item->GetStatus() != 0)
        {
            spdlog::error("***Processing item error found: {}", item->GetStatus());
            return -1;

        }
    }
    //auto found = std::find_if(tasksVector.begin(), tasksVector.end(), [](auto& f) { return f->GetStatus() == -1; });
    //if (found != tasksVector.end()) {
    //    std::cout << "***STOP*** error found: " << (*found)->GetStatus() << std::endl;
    //    return -1;
    //}


    return 0;
}


















int FolderConvert::ConverAudioFolder2(const std::filesystem::path& directory, const ScanInfo scanInfo, bool bAsync)
{
    std::vector<std::shared_ptr<MediaConversionTask>> tasksVector;

    std::vector<MediaConversionTask> AlbumConvertTask;

    std::vector<std::shared_ptr<std::vector<MediaConversionTask>>> tasksVector2;




    for (auto& mediaFile : scanInfo.mediaList) {
        fs::path targetPath = mediaFile.path();
        targetPath.replace_extension(GetTargetFileType());

        fs::path targetTMPPath = mediaFile.path();
        fs::path targetTMPFileName = targetTMPPath.stem() += fs::path{ "_TMP" };
        targetTMPPath.replace_filename(targetTMPFileName);
        targetTMPPath += GetTargetFileType();

        //     fs::path targetTMPPath = _TMPDirectory += entry.path().stem() += fs::path{ "_TMP" } += fs::path{ _TargetFileType };

        std::shared_ptr<MediaConversionTask> pTask = bAsync ? std::make_shared<MediaConversionAsyncTask>(mediaFile.path(), targetPath, targetTMPPath) : std::make_shared<MediaConversionTask>(mediaFile.path(), targetPath, targetTMPPath);
        tasksVector.push_back(pTask);
    }



    //process all files in current directory
    int processStatus{ 0 };
	for (auto& task : tasksVector) {
		task->Run();
		if (task->GetStatus() == -1) {
			spdlog::error("***ERROR*** Media convert error: {}", task->GetStatus());
		}
	}
	for (auto& task : tasksVector) {
		task->PostRun();
		if (task->GetStatus() != 0)
		{
			spdlog::error("***STOP*** error found: {}", task->GetStatus());
		}
	}

    for (auto& item : tasksVector)
    {
        if (item->GetStatus() != 0)
        {
            spdlog::error("***STOP***2 error found: {}", item->GetStatus());
            return -1;

        }
    }


    //auto found = std::find_if(tasksVector.begin(), tasksVector.end(), [](auto& f) { return f->GetStatus() == -1; });
    //if (found != tasksVector.end()) {
    //    std::cout << "***STOP*** error found: " << (*found)->GetStatus() << std::endl;
    //    return -1;
    //}


    return 0;
}
