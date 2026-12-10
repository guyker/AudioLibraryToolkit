//

#include <iostream>
#include <atomic>
#include <cstdint>
#include <cctype>
#include <cwctype>
#include <fstream>
#include <filesystem>
#include <iterator>
#include <array>
#include <algorithm>
#include <mutex>
#include <future>

#include <chrono>
#include <thread>


#include <iomanip>
#include <iostream>


#include <cassert>
#include <cerrno>
#include <charconv>
#include <exception>
#include <limits>

#include <sstream>
#include <string>
#include <set>
#include <map>
#include <memory>
#include <system_error>
#include <any>
#include <string_view>

#include <spdlog/spdlog.h>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <rapidjson/document.h>
#include <rapidjson/istreamwrapper.h>
#include <rapidjson/prettywriter.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

extern "C" {
#include <libavutil/sha.h>
}

#include "AlbumCollection.h"
#include "CatalogExtractionSelection.h"
#include "MediaRecordJson.h"
#include "ApplicationServices.h"
#include "BoundedTaskRunner.h"
#include "CommandLine.h"
#include "FolderConvert.h"
#include "WorkerProtocol.h"
#include "AudioRepair.h"
#include "RepairCategoryOptions.h"
#include "FlacMetadata.h"
#include "DuplicateComparison.h"
#include "DecodeAnalyzer.h"
#include "TagLibReader.h"
#include "DuplicateMatcher.h"
#include "DuplicateReview.h"
#include "OutputLayout.h"

#include "MediaInformation.h"

#include "MediaConversionTask.h"
#include "MediaConversionAsyncTask.h"
#include "AppSettings.h"
#include "CommonUtils.h"
#include "RunLogging.h"


#include "PlatformUtils.h"

#include "FFmpeg.h"
#include "FFmpegRuntime.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <process.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;


enum class ConvertActionEnum {
    NullEnum, ConvertLibraryEnum, CatalogLibraryEnum, ProcessJSONEnum, RepairEnum,
    MoreToolsEnum, UnfinishedWorkEnum, ManageCatalogsEnum, ExitEnum, BackToMainMenuEnum
};


namespace
{
#ifdef _WIN32
HANDLE workerJobHandle{ nullptr };
#endif

bool prepareWorkerProcessGroup(std::string& error)
{
#ifdef _WIN32
    workerJobHandle = CreateJobObjectW(nullptr, nullptr);
    if (workerJobHandle == nullptr) {
        error = "Cannot create worker process job: " +
            std::system_category().message(static_cast<int>(GetLastError()));
        return false;
    }

    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(workerJobHandle, JobObjectExtendedLimitInformation,
            &limits, sizeof(limits)) ||
        !AssignProcessToJobObject(workerJobHandle, GetCurrentProcess())) {
        const auto failure = GetLastError();
        CloseHandle(workerJobHandle);
        workerJobHandle = nullptr;
        error = "Cannot enable worker process containment: " +
            std::system_category().message(static_cast<int>(failure));
        return false;
    }
#else
    if (getpgrp() != getpid() && setpgid(0, 0) != 0) {
        error = "Cannot create worker process group: " + std::system_category().message(errno);
        return false;
    }
#endif
    return true;
}

std::string pathToUtf8(const fs::path& path)
{
    return CommonUtils::path_to_utf8(path);
}

fs::path pathFromUtf8(const std::string& path)
{
    return CommonUtils::path_from_utf8(path);
}

void logConfigurationPath(const std::vector<const char*>& arguments)
{
    try {
        std::optional<fs::path> explicitPath;
        for (std::size_t index = 1; index < arguments.size(); ++index) {
            const std::string_view argument = arguments[index] == nullptr ? "" : arguments[index];
            if (argument == "--") break;
            if (argument == "--config" && index + 1 < arguments.size() && arguments[index + 1] != nullptr) {
                explicitPath = pathFromUtf8(arguments[index + 1]);
                break;
            }
            if (argument.starts_with("--config=")) {
                explicitPath = pathFromUtf8(std::string(argument.substr(9)));
                break;
            }
        }
        const auto configPath = fs::absolute(explicitPath ? *explicitPath :
            PlatformUtils::UserConfigDirectory() / AppSettingsJson::DefaultConfigFileName).lexically_normal();
        spdlog::info("Configuration file: '{}'. You can open and edit this file.", pathToUtf8(configPath));
    }
    catch (const std::exception& error) {
        spdlog::error("Cannot determine the configuration file path: {}", error.what());
    }
}

fs::path scanOutputIoPath(const fs::path& path)
{
#ifdef _WIN32
    // Archive names can exceed MAX_PATH even when the containing directory does not.
    return PlatformUtils::WindowsLongPath(path, true);
#else
    return path;
#endif
}

fs::path uniqueSiblingPath(const fs::path& path, const char* marker, const char* prefix = ".afc")
{
    static std::atomic_uint64_t sequence{ 0 };
    const auto timestamp = std::chrono::steady_clock::now().time_since_epoch().count();
#ifdef _WIN32
    const auto processId = _getpid();
#else
    const auto processId = getpid();
#endif
    fs::path filename = prefix;
    filename += fs::path(marker);
    filename += fs::path(std::to_string(processId) + "-" + std::to_string(timestamp) +
        "-" + std::to_string(++sequence));
    return path.parent_path() / filename;
}

bool isSameOrChildPath(const fs::path& candidate, const fs::path& base);

fs::path makeScanStagingDirectory(const fs::path& sourceRoot)
{
    std::error_code ec;
    const auto tempRoot = fs::temp_directory_path(ec);
    if (ec) throw fs::filesystem_error("Cannot locate a temporary directory", ec);
    const auto canonicalTempRoot = fs::weakly_canonical(tempRoot, ec);
    if (ec) throw fs::filesystem_error("Cannot validate the temporary directory", ec);
    const auto canonicalSource = fs::weakly_canonical(sourceRoot, ec);
    if (ec) throw fs::filesystem_error("Cannot validate the source library", ec);
    if (isSameOrChildPath(canonicalTempRoot, canonicalSource)) {
        throw std::runtime_error("The system temporary directory overlaps the source library.");
    }

    static std::atomic_uint64_t sequence{ 0 };
    const auto timestamp = std::chrono::steady_clock::now().time_since_epoch().count();
    for (unsigned attempt = 0; attempt < 128; ++attempt) {
        const auto candidate = tempRoot / ("afc-scan-" + std::to_string(timestamp) + "-" +
            std::to_string(++sequence) + "-" + std::to_string(attempt));
        if (!fs::create_directory(candidate, ec)) {
            if (ec) throw fs::filesystem_error("Cannot create scan staging directory", candidate, ec);
            continue;
        }
#ifndef _WIN32
        fs::permissions(candidate, fs::perms::owner_all, fs::perm_options::replace, ec);
        if (ec) {
            std::error_code cleanupError;
            fs::remove(candidate, cleanupError);
            throw fs::filesystem_error("Cannot secure scan staging directory", candidate, ec);
        }
#endif
        const auto canonicalCandidate = fs::weakly_canonical(candidate, ec);
        if (ec || isSameOrChildPath(canonicalCandidate, canonicalSource) ||
            isSameOrChildPath(canonicalSource, canonicalCandidate)) {
            std::error_code cleanupError;
            fs::remove(candidate, cleanupError);
            throw std::runtime_error("Scan staging directory overlaps the source library.");
        }
        return candidate;
    }
    throw std::runtime_error("Cannot reserve a unique scan staging directory.");
}

bool isSameOrChildPath(const fs::path& candidate, const fs::path& base)
{
    auto candidatePart = candidate.begin();
    auto basePart = base.begin();
    for (; basePart != base.end(); ++basePart, ++candidatePart) {
        if (candidatePart == candidate.end()) {
            return false;
        }
#ifdef _WIN32
        const auto& candidateValue = candidatePart->native();
        const auto& baseValue = basePart->native();
        if (CompareStringOrdinal(
                candidateValue.c_str(), static_cast<int>(candidateValue.size()),
                baseValue.c_str(), static_cast<int>(baseValue.size()), TRUE) != CSTR_EQUAL) {
#else
        if (*candidatePart != *basePart) {
#endif
            return false;
        }
    }
    return true;
}

std::string directoryNameUtf8(const fs::path& directory)
{
    const auto name = directory.lexically_normal().filename();
    return name.empty() ? "library" : pathToUtf8(name);
}

bool isGeneratedJsonOutput(const fs::directory_entry& entry, std::error_code& ec)
{
    if (!entry.is_regular_file(ec) || ec) {
        return false;
    }
    auto filename = CommonUtils::path_to_utf8(entry.path().filename());
    std::ranges::transform(filename, filename.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    return filename.starts_with("media_out_") &&
        MediaTrack::FileExtension(entry.path()) == u8".json";
}

struct ScanManifestBatch
{
    std::string file;
    std::uint64_t sizeBytes{ 0 };
    std::string sha256;
};

struct ScanManifestArchive
{
    std::string sourcePath;
    std::string file;
    std::uint64_t sizeBytes{ 0 };
    std::string sha256;
};

struct ScanManifestData
{
    std::string id;
    std::string producingCatalogRunId;
    std::vector<ScanManifestBatch> batches;
    std::vector<ScanManifestArchive> archives;
    std::map<std::string, std::size_t> unsupportedFormats;
    SourceFolderScope::Folders excludedFolders;
};

template <typename Writer>
void writeFolderExclusions(Writer& writer, const SourceFolderScope::Folders& folders)
{
    writer.StartArray();
    for (const auto& folder : folders) {
        const auto path = folder.generic_u8string();
        writer.String(reinterpret_cast<const char*>(path.data()), static_cast<rapidjson::SizeType>(path.size()));
    }
    writer.EndArray();
}

template <typename Writer>
void writeLibraryFolderExclusions(Writer& writer, const SourceFolderScope::Libraries& exclusions,
    const std::string& libraryId)
{
    const auto scope = exclusions.find(libraryId);
    if (scope == exclusions.end()) return;
    writer.Key("excludedFolders");
    writeFolderExclusions(writer, scope->second);
}

using ScanBatchFingerprint = std::pair<std::uintmax_t, std::string>;
using ScanBatchFingerprints = std::map<std::string, ScanBatchFingerprint>;

std::optional<std::string> sha256File(const fs::path& path)
{
    std::unique_ptr<AVSHA, decltype(&av_free)> hash(av_sha_alloc(), &av_free);
    if (!hash || av_sha_init(hash.get(), 256) < 0) return std::nullopt;
    std::ifstream input(path, std::ios::binary);
    if (!input) return std::nullopt;
    std::array<std::uint8_t, 64 * 1024> buffer{};
    while (input) {
        input.read(reinterpret_cast<char*>(buffer.data()),
            static_cast<std::streamsize>(buffer.size()));
        const auto count = input.gcount();
        if (count > 0) {
            av_sha_update(hash.get(), buffer.data(), static_cast<unsigned int>(count));
        }
    }
    if (!input.eof()) return std::nullopt;
    std::array<std::uint8_t, 32> digest{};
    av_sha_final(hash.get(), digest.data());
    static constexpr char hex[] = "0123456789abcdef";
    std::string result;
    result.reserve(digest.size() * 2);
    for (const auto byte : digest) {
        result.push_back(hex[byte >> 4]);
        result.push_back(hex[byte & 0x0f]);
    }
    return result;
}

std::optional<std::string> sha256Text(std::string_view value)
{
    std::unique_ptr<AVSHA, decltype(&av_free)> hash(av_sha_alloc(), &av_free);
    if (!hash || av_sha_init(hash.get(), 256) < 0) return std::nullopt;
    constexpr std::size_t chunkSize = 64 * 1024;
    for (std::size_t offset = 0; offset < value.size(); offset += chunkSize) {
        const auto count = (std::min)(chunkSize, value.size() - offset);
        av_sha_update(hash.get(),
            reinterpret_cast<const std::uint8_t*>(value.data() + offset),
            static_cast<unsigned int>(count));
    }
    std::array<std::uint8_t, 32> digest{};
    av_sha_final(hash.get(), digest.data());
    static constexpr char hex[] = "0123456789abcdef";
    std::string result;
    result.reserve(digest.size() * 2);
    for (const auto byte : digest) {
        result.push_back(hex[byte >> 4]);
        result.push_back(hex[byte & 0x0f]);
    }
    return result;
}

bool isLowerHex(std::string_view value)
{
    return std::ranges::all_of(value, [](unsigned char ch) {
        return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
    });
}

bool isSafeManifestBatchName(const std::string& name)
{
    return name.starts_with("media_out_") && name.ends_with(".json") &&
        fs::path(name).filename() == fs::path(name) &&
        name.find_first_of("/\\") == std::string::npos;
}

bool isSafeManifestArchiveName(const std::string& name)
{
    constexpr std::string_view prefix = "scan_metadata_";
    constexpr std::string_view suffix = ".flac-metadata";
    constexpr std::string_view jsonSuffix = ".flac-metadata.json";
    const bool binary = name.size() == prefix.size() + 64 + suffix.size() && name.ends_with(suffix);
    const bool json = name.size() == prefix.size() + 64 + jsonSuffix.size() && name.ends_with(jsonSuffix);
    return (binary || json) && name.starts_with(prefix) &&
        isLowerHex(name.substr(prefix.size(), 64)) &&
        name.find_first_of("/\\") == std::string::npos;
}

bool parseScanManifest(const fs::path& path, ScanManifestData& manifest)
{
    std::error_code ec;
    const auto status = fs::symlink_status(path, ec);
    if (ec || !fs::is_regular_file(status)) {
        spdlog::error("Scan manifest is not a regular file: '{}'.", pathToUtf8(path));
        return false;
    }
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        spdlog::error("Cannot open scan manifest '{}'.", pathToUtf8(path));
        return false;
    }
    rapidjson::Document document;
    rapidjson::IStreamWrapper stream(input);
    document.ParseStream(stream);
    if (document.HasParseError() || !document.IsObject() ||
        !document.HasMember("schema") || !document["schema"].IsString() ||
        std::string(document["schema"].GetString()) != "AudioFormatConverter.ScanManifest" ||
        !document.HasMember("schemaVersion") || !document["schemaVersion"].IsInt() ||
        document["schemaVersion"].GetInt() != 1 ||
        !document.HasMember("scanId") || !document["scanId"].IsString() ||
        document["scanId"].GetStringLength() == 0 ||
        !document.HasMember("batches") || !document["batches"].IsArray() ||
        !document.HasMember("archives") || !document["archives"].IsArray()) {
        spdlog::error("Invalid scan manifest '{}'.", pathToUtf8(path));
        return false;
    }

    ScanManifestData parsed;
    parsed.id = std::string(document["scanId"].GetString(),
        document["scanId"].GetStringLength());
    if (document.HasMember("producingCatalogRunId")) {
        const auto& run = document["producingCatalogRunId"];
        if (!run.IsString() || run.GetStringLength() == 0) {
            spdlog::error("Invalid producing catalog run in scan manifest '{}'.", pathToUtf8(path));
            return false;
        }
        parsed.producingCatalogRunId.assign(run.GetString(), run.GetStringLength());
    }
    std::set<std::string> names;
    for (const auto& batch : document["batches"].GetArray()) {
        if (!batch.IsObject() || !batch.HasMember("file") || !batch["file"].IsString() ||
            !batch.HasMember("sizeBytes") || !batch["sizeBytes"].IsUint64() ||
            !batch.HasMember("sha256") || !batch["sha256"].IsString()) {
            spdlog::error("Invalid batch entry in scan manifest '{}'.", pathToUtf8(path));
            return false;
        }
        ScanManifestBatch item{
            std::string(batch["file"].GetString(), batch["file"].GetStringLength()),
            batch["sizeBytes"].GetUint64(),
            std::string(batch["sha256"].GetString(), batch["sha256"].GetStringLength())
        };
        if (!isSafeManifestBatchName(item.file) || item.sha256.size() != 64 ||
            !isLowerHex(item.sha256) || !names.insert(item.file).second) {
            spdlog::error("Unsafe or duplicate batch reference in scan manifest '{}'.", pathToUtf8(path));
            return false;
        }
        parsed.batches.push_back(std::move(item));
    }
    names.clear();
    for (const auto& archive : document["archives"].GetArray()) {
        if (!archive.IsObject() || !archive.HasMember("sourcePath") ||
            !archive["sourcePath"].IsString() || !archive.HasMember("file") ||
            !archive["file"].IsString() || !archive.HasMember("sizeBytes") ||
            !archive["sizeBytes"].IsUint64() || !archive.HasMember("sha256") ||
            !archive["sha256"].IsString()) {
            spdlog::error("Invalid archive entry in scan manifest '{}'.", pathToUtf8(path));
            return false;
        }
        ScanManifestArchive item{
            std::string(archive["sourcePath"].GetString(), archive["sourcePath"].GetStringLength()),
            std::string(archive["file"].GetString(), archive["file"].GetStringLength()),
            archive["sizeBytes"].GetUint64(),
            std::string(archive["sha256"].GetString(), archive["sha256"].GetStringLength())
        };
        if (!isSafeManifestArchiveName(item.file) || item.sha256.size() != 64 ||
            !isLowerHex(item.sha256) || !names.insert(item.file).second) {
            spdlog::error("Unsafe or duplicate archive reference in scan manifest '{}'.", pathToUtf8(path));
            return false;
        }
        parsed.archives.push_back(std::move(item));
    }
    if (document.HasMember("unsupportedFormats")) {
        if (!document["unsupportedFormats"].IsArray()) {
            spdlog::error("Invalid unsupportedFormats in scan manifest '{}'.", pathToUtf8(path));
            return false;
        }
        for (const auto& format : document["unsupportedFormats"].GetArray()) {
            if (!format.IsObject() || !format.HasMember("format") || !format["format"].IsString() ||
                !format.HasMember("count") || !format["count"].IsUint64() ||
                format["count"].GetUint64() > (std::numeric_limits<std::size_t>::max)()) {
                spdlog::error("Invalid unsupported format entry in scan manifest '{}'.", pathToUtf8(path));
                return false;
            }
            parsed.unsupportedFormats.emplace(
                std::string(format["format"].GetString(), format["format"].GetStringLength()),
                static_cast<std::size_t>(format["count"].GetUint64()));
        }
    }
    manifest = std::move(parsed);
    return true;
}

bool writeScanManifest(const fs::path& stagedDirectory, ScanManifestData& manifest,
    MetadataSidecarFormat archiveFormat, bool archiveOnly = false)
{
    std::error_code ec;
    for (fs::directory_iterator it(stagedDirectory, ec), end; !ec && it != end; it.increment(ec)) {
        if (!isGeneratedJsonOutput(*it, ec)) continue;
        if (ec) break;
        const auto size = fs::file_size(it->path(), ec);
        const auto digest = ec ? std::nullopt : sha256File(it->path());
        if (ec || !digest) {
            spdlog::error("Cannot inventory staged scan batch '{}'.", pathToUtf8(it->path()));
            return false;
        }
        manifest.batches.push_back({
            pathToUtf8(it->path().filename()), size, *digest
        });
    }
    if (ec || (!archiveOnly && manifest.batches.empty())) {
        spdlog::error("Cannot inventory all staged scan batches: {}",
            ec ? ec.message() : "no batches were written");
        return false;
    }
    std::ranges::sort(manifest.batches, {}, &ScanManifestBatch::file);

    rapidjson::StringBuffer buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    writer.StartObject();
    writer.Key("schema"); writer.String("AudioFormatConverter.ScanManifest");
    writer.Key("schemaVersion"); writer.Int(1);
    writer.Key("scanId"); writer.String(manifest.id.data(),
        static_cast<rapidjson::SizeType>(manifest.id.size()));
    if (!manifest.excludedFolders.empty()) {
        writer.Key("excludedFolders");
        writeFolderExclusions(writer, manifest.excludedFolders);
    }
    if (!manifest.producingCatalogRunId.empty()) {
        writer.Key("producingCatalogRunId");
        writer.String(manifest.producingCatalogRunId.data(),
            static_cast<rapidjson::SizeType>(manifest.producingCatalogRunId.size()));
    }
    writer.Key("batchIntegrity");
    writer.String("SHA-256 of every staged media_out_*.json file; consumers must match the complete set.");
    writer.Key("archivePolicy");
    const std::string archivePolicy = archiveFormat == MetadataSidecarFormat::None
        ? std::string("Disabled: no byte-exact metadata archives were created.")
        : std::string("Enabled (") + MetadataSidecarFormatKey(archiveFormat) +
            "): exact native FLAC metadata bytes only; non-native formats are listed as unsupported.";
    writer.String(archivePolicy.c_str(), static_cast<rapidjson::SizeType>(archivePolicy.size()));
    writer.Key("batches"); writer.StartArray();
    for (const auto& batch : manifest.batches) {
        writer.StartObject();
        writer.Key("file"); writer.String(batch.file.data(),
            static_cast<rapidjson::SizeType>(batch.file.size()));
        writer.Key("sizeBytes"); writer.Uint64(batch.sizeBytes);
        writer.Key("sha256"); writer.String(batch.sha256.data(),
            static_cast<rapidjson::SizeType>(batch.sha256.size()));
        writer.EndObject();
    }
    writer.EndArray();
    writer.Key("archives"); writer.StartArray();
    for (const auto& archive : manifest.archives) {
        writer.StartObject();
        writer.Key("sourcePath"); writer.String(archive.sourcePath.data(),
            static_cast<rapidjson::SizeType>(archive.sourcePath.size()));
        writer.Key("file"); writer.String(archive.file.data(),
            static_cast<rapidjson::SizeType>(archive.file.size()));
        writer.Key("sizeBytes"); writer.Uint64(archive.sizeBytes);
        writer.Key("sha256"); writer.String(archive.sha256.data(),
            static_cast<rapidjson::SizeType>(archive.sha256.size()));
        writer.EndObject();
    }
    writer.EndArray();
    writer.Key("unsupportedFormats"); writer.StartArray();
    for (const auto& [format, count] : manifest.unsupportedFormats) {
        writer.StartObject();
        writer.Key("format"); writer.String(format.data(),
            static_cast<rapidjson::SizeType>(format.size()));
        writer.Key("count"); writer.Uint64(count);
        writer.EndObject();
    }
    writer.EndArray();
    writer.EndObject();

    const auto path = stagedDirectory / "scan-manifest.json";
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(buffer.GetString(), static_cast<std::streamsize>(buffer.GetSize()));
    output.close();
    if (!output) {
        spdlog::error("Cannot write scan manifest '{}'.", pathToUtf8(path));
        return false;
    }
    return true;
}

bool validateScanManifest(const fs::path& inputDirectory,
    const std::vector<fs::path>& jsonFiles, const DirectoryContentEntryList* albums,
    const ScanBatchFingerprints* verifiedBatchFingerprints = nullptr,
    bool requireCompleteScan = false)
{
    const auto path = inputDirectory / "scan-manifest.json";
    std::error_code ec;
    const auto status = fs::symlink_status(path, ec);
    if (ec == std::errc::no_such_file_or_directory ||
        (!ec && status.type() == fs::file_type::not_found)) {
        if (requireCompleteScan) {
            spdlog::error("Database reconciliation requires a complete successful scan manifest.");
            return false;
        }
        if (albums != nullptr && std::ranges::any_of(*albums, [](const MediaAlbum& album) {
                return album.scanManifestId.has_value();
            })) {
            spdlog::error("Catalog batches refer to a missing scan manifest.");
            return false;
        }
        return true;
    }
    if (ec || !fs::is_regular_file(status)) {
        spdlog::error("Cannot safely read scan manifest '{}'.", pathToUtf8(path));
        return false;
    }
    ScanManifestData manifest;
    if (!parseScanManifest(path, manifest)) return false;
    std::map<std::string, const fs::path*> actual;
    for (const auto& file : jsonFiles) {
        std::error_code parentError;
        const bool isInInputDirectory = fs::equivalent(
            file.parent_path(), inputDirectory, parentError);
        if (parentError || !isInInputDirectory ||
            !actual.emplace(pathToUtf8(file.filename()), &file).second) {
            spdlog::error("Duplicate or unexpected JSON batch path '{}'.", pathToUtf8(file));
            return false;
        }
    }
    if (actual.size() != manifest.batches.size()) {
        spdlog::error("Scan batch set is incomplete or contains unlisted files.");
        return false;
    }
    for (const auto& batch : manifest.batches) {
        const auto found = actual.find(batch.file);
        if (found == actual.end()) {
            spdlog::error("Scan batch '{}' is missing.", batch.file);
            return false;
        }
        const auto batchStatus = fs::symlink_status(*found->second, ec);
        if (ec || !fs::is_regular_file(batchStatus)) {
            spdlog::error("Scan batch '{}' is not a regular file.", batch.file);
            return false;
        }
        std::uintmax_t size = 0;
        std::optional<std::string> digest;
        if (verifiedBatchFingerprints != nullptr) {
            const auto fingerprint = verifiedBatchFingerprints->find(batch.file);
            if (fingerprint == verifiedBatchFingerprints->end()) {
                spdlog::error("Scan batch '{}' was not fingerprinted while loading the cache.", batch.file);
                return false;
            }
            size = fingerprint->second.first;
            digest = fingerprint->second.second;
        }
        else {
            size = fs::file_size(*found->second, ec);
            digest = ec ? std::nullopt : sha256File(*found->second);
        }
        if (ec || !digest || size != batch.sizeBytes || *digest != batch.sha256) {
            spdlog::error("Scan batch '{}' does not match its manifest.", batch.file);
            return false;
        }
    }
    for (const auto& archive : manifest.archives) {
        const auto archivePath = scanOutputIoPath(inputDirectory / pathFromUtf8(archive.file));
        const auto archiveStatus = fs::symlink_status(archivePath, ec);
        if (ec || !fs::is_regular_file(archiveStatus)) {
            spdlog::error("Metadata archive '{}' is missing or unsafe.", archive.file);
            return false;
        }
        const auto size = fs::file_size(archivePath, ec);
        const auto digest = ec ? std::nullopt : sha256File(archivePath);
        if (ec || !digest || size != archive.sizeBytes || *digest != archive.sha256) {
            spdlog::error("Metadata archive '{}' does not match its manifest.", archive.file);
            return false;
        }
    }
    if (albums != nullptr) {
        for (const auto& album : *albums) {
            if (!album.scanManifestId || *album.scanManifestId != manifest.id) {
                spdlog::error("Album '{}' has a missing or inconsistent scan manifest identity.",
                    pathToUtf8(album.path.path()));
                return false;
            }
        }
    }
    return true;
}

bool archiveBatchMetadata(const DirectoryContentEntryList& albums, const fs::path& libraryRoot,
    const fs::path& stagedDirectory, ScanManifestData& manifest, MetadataSidecarFormat format,
    std::vector<ScanDiagnostic>& diagnostics)
{
    for (const auto& album : albums) {
        for (const auto& track : album.trackList) {
            const auto source = album.path.path() / track.trackPath;
            if (!MediaTrack::IsFileAcceptedAudioFile(source)) continue;
            const auto fail = [&](const std::string& message) {
                spdlog::error("Cannot archive metadata for '{}': {}", pathToUtf8(source), message);
                diagnostics.push_back({
                    pathToUtf8(album.path.path()), pathToUtf8(source),
                    { "metadata_archive", "flac", DiagnosticCode::ScanMetadataArchiveFailed,
                        DiagnosticSeverity::Error, message }
                });
                return false;
            };
            if (!track.catalogRecord) return fail("Track has no catalog record.");
            std::string extension = pathToUtf8(source.extension());
            std::ranges::transform(extension, extension.begin(), [](unsigned char ch) {
                return static_cast<char>(std::tolower(ch));
            });
            std::string trackFormat = track.catalogRecord->format;
            std::ranges::transform(trackFormat, trackFormat.begin(), [](unsigned char ch) {
                return static_cast<char>(std::tolower(ch));
            });
            if (extension != ".flac" || trackFormat != "flac") {
                const auto unsupported = trackFormat.empty() ? extension : trackFormat;
                ++manifest.unsupportedFormats[unsupported];
                continue;
            }
            const auto relativePath = source.lexically_relative(libraryRoot);
            if (relativePath.empty() || relativePath.is_absolute() ||
                std::ranges::any_of(relativePath, [](const fs::path& component) {
                    return component == "..";
                })) {
                return fail("Track path is not inside the scanned library.");
            }
            const auto sourcePath = pathToUtf8(relativePath);
            const auto pathHash = sha256Text(sourcePath);
            if (!pathHash) return fail("Cannot calculate a stable archive name.");
            for (const auto concrete : SidecarFormats(format)) {
                const bool json = concrete == MetadataSidecarFormat::Json;
                const auto archiveName = "scan_metadata_" + *pathHash +
                    (json ? ".flac-metadata.json" : ".flac-metadata");
                const auto stagedArchive = scanOutputIoPath(stagedDirectory / archiveName);
                std::string readable;
                if (json) {
                    try {
                        readable = MediaTrack::toJsonString(track.formatInfo);
                    }
                    catch (const std::exception& ex) {
                        return fail(std::string("Cannot serialize readable metadata: ") + ex.what());
                    }
                }
                bool preparedInput = false;
                if (!FlacMetadata::Save(source, stagedArchive, concrete, readable, {}, preparedInput) ||
                    preparedInput || !FlacMetadata::Verify(source, stagedArchive, concrete)) {
                    return fail("Native FLAC metadata archive creation or verification failed.");
                }
                std::error_code ec;
                const auto size = fs::file_size(stagedArchive, ec);
                const auto digest = ec ? std::nullopt : sha256File(stagedArchive);
                if (ec || !digest) return fail("Cannot inventory the verified metadata archive.");
                manifest.archives.push_back({ sourcePath, archiveName, size, *digest });
            }
        }
    }
    return true;
}

struct ScanReport
{
    std::string runId;
    std::string status;
    std::string scanTier;
    std::string sourceRoot;
    std::string outputDirectory;
    std::optional<bool> sqliteCommitted;
    const char* catalogJsonOutcome{nullptr};
    const char* catalogArchiveOutcome{nullptr};
    ScanDiscoveryCounts discovery;
    std::size_t albumsSerialized{ 0 };
    std::size_t tracksSerialized{ 0 };
    std::size_t batchesStaged{ 0 };
    std::size_t batchesInstalled{ 0 };
    std::vector<ScanDiagnostic> diagnostics;
    std::int64_t durationMs{ 0 };
    SourceFolderScope::Folders excludedFolders;
};

std::string serializeScanReport(const ScanReport& report)
{
    rapidjson::StringBuffer buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    writer.StartObject();
    writer.Key("schemaVersion");
    writer.Int(3);
    writer.Key("runId");
    writer.String(report.runId.data(), static_cast<rapidjson::SizeType>(report.runId.size()));
    writer.Key("status");
    writer.String(report.status.data(), static_cast<rapidjson::SizeType>(report.status.size()));
    writer.Key("scanTier");
    writer.String(report.scanTier.data(), static_cast<rapidjson::SizeType>(report.scanTier.size()));
    writer.Key("sourceRoot");
    writer.String(report.sourceRoot.data(), static_cast<rapidjson::SizeType>(report.sourceRoot.size()));
    writer.Key("outputDirectory");
    writer.String(report.outputDirectory.data(),
        static_cast<rapidjson::SizeType>(report.outputDirectory.size()));
    if (report.sqliteCommitted.has_value()) {
        writer.Key("sqliteCommitted");
        writer.Bool(*report.sqliteCommitted);
    }
    if (!report.excludedFolders.empty()) {
        writer.Key("excludedFolders");
        writeFolderExclusions(writer, report.excludedFolders);
    }
    if (report.catalogJsonOutcome) {
        writer.Key("catalogJsonOutcome"); writer.String(report.catalogJsonOutcome);
        writer.Key("catalogArchiveOutcome"); writer.String(report.catalogArchiveOutcome);
    }
    writer.Key("counts");
    writer.StartObject();
    writer.Key("albumsDiscovered");
    writer.Uint64(report.discovery.albums);
    writer.Key("tracksDiscovered");
    writer.Uint64(report.discovery.tracks);
    writer.Key("albumsSerialized");
    writer.Uint64(report.albumsSerialized);
    writer.Key("tracksSerialized");
    writer.Uint64(report.tracksSerialized);
    writer.Key("batchesStaged");
    writer.Uint64(report.batchesStaged);
    writer.Key("batchesInstalled");
    writer.Uint64(report.batchesInstalled);
    writer.Key("diagnostics");
    writer.Uint64(report.diagnostics.size());
    writer.EndObject();
    const auto writeExtensionCounts = [&](const auto& counts) {
        writer.StartObject();
        for (const auto& [extension, count] : counts) {
            writer.Key(extension.data(), static_cast<rapidjson::SizeType>(extension.size()));
            writer.Uint64(count);
        }
        writer.EndObject();
    };
    writer.Key("fileExtensions");
    writer.StartObject();
    writer.Key("acceptedAudio");
    writeExtensionCounts(report.discovery.audioByExtension);
    writer.Key("skippedRegularFiles");
    writeExtensionCounts(report.discovery.skippedByExtension);
    writer.EndObject();
    writer.Key("skippedFiles");
    writer.StartArray();
    for (const auto& file : report.discovery.skippedFiles) {
        writer.StartObject();
        writer.Key("path");
        writer.String(file.relativePath.data(), static_cast<rapidjson::SizeType>(file.relativePath.size()));
        writer.Key("extension");
        writer.String(file.extension.data(), static_cast<rapidjson::SizeType>(file.extension.size()));
        if (file.sizeBytes) {
            writer.Key("sizeBytes"); writer.Uint64(*file.sizeBytes);
        }
        writer.Key("reason");
        writer.String(file.reason.data(), static_cast<rapidjson::SizeType>(file.reason.size()));
        writer.EndObject();
    }
    writer.EndArray();
    writer.Key("durationMs");
    writer.Int64(report.durationMs);
    writer.Key("diagnostics");
    writer.StartArray();
    for (const auto& entry : report.diagnostics) {
        writer.StartObject();
        if (entry.albumPath) {
            writer.Key("albumPath");
            writer.String(entry.albumPath->data(),
                static_cast<rapidjson::SizeType>(entry.albumPath->size()));
        }
        if (entry.filePath) {
            writer.Key("filePath");
            writer.String(entry.filePath->data(),
                static_cast<rapidjson::SizeType>(entry.filePath->size()));
        }
        if (entry.affectedPath) {
            writer.Key("affectedPath");
            writer.String(entry.affectedPath->data(),
                static_cast<rapidjson::SizeType>(entry.affectedPath->size()));
        }
        if (entry.nativeErrorCode) {
            writer.Key("nativeErrorCode");
            writer.Int(*entry.nativeErrorCode);
        }
        if (entry.nativeErrorCategory) {
            writer.Key("nativeErrorCategory");
            writer.String(entry.nativeErrorCategory->data(),
                static_cast<rapidjson::SizeType>(entry.nativeErrorCategory->size()));
        }
        writer.Key("stage");
        writer.String(entry.diagnostic.stage.data(),
            static_cast<rapidjson::SizeType>(entry.diagnostic.stage.size()));
        writer.Key("source");
        writer.String(entry.diagnostic.source.data(),
            static_cast<rapidjson::SizeType>(entry.diagnostic.source.size()));
        writer.Key("code");
        writer.String(entry.diagnostic.code.data(),
            static_cast<rapidjson::SizeType>(entry.diagnostic.code.size()));
        writer.Key("severity");
        writer.String(DiagnosticSeverityName(entry.diagnostic.severity));
        writer.Key("message");
        writer.String(entry.diagnostic.message.data(),
            static_cast<rapidjson::SizeType>(entry.diagnostic.message.size()));
        writer.EndObject();
    }
    writer.EndArray();
    writer.EndObject();
    if (!writer.IsComplete()) {
        throw std::runtime_error("Could not serialize scan diagnostics report.");
    }
    return std::string(buffer.GetString(), buffer.GetSize());
}

bool installScanReport(const fs::path& targetDirectory, const fs::path& libraryRoot,
    const ScanReport& report,
    PlatformUtils::ScopedCurrentDirectory* existingDirectoryAnchor = nullptr)
{
    PlatformUtils::ScopedCurrentDirectory ownedDirectoryAnchor;
    auto* outputDirectory = existingDirectoryAnchor != nullptr
        ? existingDirectoryAnchor : &ownedDirectoryAnchor;
    if (existingDirectoryAnchor == nullptr) {
        if (!outputDirectory->EnterValidatedDirectory(targetDirectory, libraryRoot, true)) {
            spdlog::error("Cannot safely enter scan report output '{}'.", pathToUtf8(targetDirectory));
            return false;
        }
    }
    else if (!outputDirectory->IsAnchored(targetDirectory)) {
        spdlog::error("Scan report output is no longer anchored at '{}'.", pathToUtf8(targetDirectory));
        return false;
    }
    const auto temporaryName =
        uniqueSiblingPath(targetDirectory / "scan-report.json", ".scan-report-").filename();
    const auto temporary = outputDirectory->ResolvePath(temporaryName);
    const auto target = outputDirectory->ResolvePath("scan-report.json");
    bool written = false;
    try {
        const auto json = serializeScanReport(report);
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        if (!file) {
            throw std::runtime_error("Could not open temporary scan report.");
        }
        file.write(json.data(), static_cast<std::streamsize>(json.size()));
        file.close();
        if (!file) {
            throw std::runtime_error("Could not write or close temporary scan report.");
        }
        written = true;
    }
    catch (const std::exception& error) {
        spdlog::error("Cannot write scan report: {}", error.what());
    }
    const bool anchored = outputDirectory->IsAnchored(targetDirectory);
    const bool installed = written && anchored &&
        MediaConversionTask::InstallOutputFile(temporary, target, true);
    if (!installed) {
        std::error_code ec;
        fs::remove(temporary, ec);
    }
    if (!anchored) {
        spdlog::error("Scan report output directory changed during writing.");
        return false;
    }
    if (existingDirectoryAnchor == nullptr && !outputDirectory->Restore()) {
        spdlog::error("Cannot restore the working directory after scan report writing.");
        return false;
    }
    return installed;
}

bool writeFallbackScanReport(const ScanReport& report,
    const std::vector<MediaDirectoryElement>& libraries)
{
    try {
        std::error_code ec;
        const auto temporaryRoot = fs::weakly_canonical(fs::temp_directory_path(), ec);
        if (ec) throw fs::filesystem_error("Cannot validate temporary directory", ec);
        for (const auto& library : libraries) {
            const auto source = fs::weakly_canonical(pathFromUtf8(library.mediaPath), ec);
            if (ec || isSameOrChildPath(temporaryRoot, source)) {
                spdlog::error("Cannot safely write a fallback report outside all source libraries.");
                return false;
            }
        }
        const auto source = pathFromUtf8(report.sourceRoot);
        const auto directory = makeScanStagingDirectory(source);
        const auto canonicalDirectory = fs::weakly_canonical(directory, ec);
        bool safe = !ec;
        for (const auto& library : libraries) {
            const auto libraryRoot = fs::weakly_canonical(pathFromUtf8(library.mediaPath), ec);
            if (ec || isSameOrChildPath(canonicalDirectory, libraryRoot) ||
                isSameOrChildPath(libraryRoot, canonicalDirectory)) {
                safe = false;
                break;
            }
        }
        if (!safe || !installScanReport(directory, source, report)) {
            fs::remove(directory, ec);
            spdlog::error("Cannot save the fallback scan report.");
            return false;
        }
        spdlog::error("Fallback scan report saved to '{}'.", pathToUtf8(directory / "scan-report.json"));
        return true;
    }
    catch (const std::exception& error) {
        spdlog::error("Cannot save the fallback scan report: {}", error.what());
        return false;
    }
}

bool installGeneratedFiles(const fs::path& stagedDirectory, const fs::path& targetDirectory,
    bool jsonReexport = false)
{
    std::error_code ec;
    const bool hadTargetDirectory = fs::exists(targetDirectory, ec);
    if (ec) {
        spdlog::error("Cannot inspect existing output '{}': {}", pathToUtf8(targetDirectory), ec.message());
        return false;
    }
    if (hadTargetDirectory) {
        const bool isDirectory = fs::is_directory(targetDirectory, ec);
        if (ec) {
            spdlog::error("Cannot inspect existing output '{}': {}", pathToUtf8(targetDirectory), ec.message());
            return false;
        }
        if (!isDirectory) {
            spdlog::error("Refusing to replace a non-directory output path '{}'.", pathToUtf8(targetDirectory));
            return false;
        }
    }
    fs::create_directories(targetDirectory, ec);
    if (ec) {
        spdlog::error("Cannot create output directory '{}': {}", pathToUtf8(targetDirectory), ec.message());
        return false;
    }

    auto removeCreatedDirectory = [&]() {
        if (!hadTargetDirectory) {
            std::error_code cleanupError;
            fs::remove(targetDirectory, cleanupError);
            if (cleanupError) {
                spdlog::warn("Cannot remove incomplete output directory '{}': {}",
                    pathToUtf8(targetDirectory), cleanupError.message());
            }
        }
    };

    const fs::directory_iterator end;
    auto collectGeneratedFiles = [&](const fs::path& directory, std::vector<fs::path>& files) {
        fs::directory_iterator iterator(directory, ec);
        for (; !ec && iterator != end; iterator.increment(ec)) {
            if (isGeneratedJsonOutput(*iterator, ec)) {
                files.push_back(iterator->path());
            }
            if (ec) {
                return false;
            }
        }
        return !ec;
    };

    std::vector<fs::path> previousCandidates;
    if (!collectGeneratedFiles(targetDirectory, previousCandidates)) {
        spdlog::error("Cannot enumerate previous JSON outputs in '{}': {}", pathToUtf8(targetDirectory), ec.message());
        removeCreatedDirectory();
        return false;
    }

    std::vector<fs::path> stagedFiles;
    if (!collectGeneratedFiles(stagedDirectory, stagedFiles)) {
        spdlog::error("Cannot enumerate staged scan outputs in '{}': {}", pathToUtf8(stagedDirectory), ec.message());
        removeCreatedDirectory();
        return false;
    }
    if (stagedFiles.empty()) {
        spdlog::error("No generated JSON files are available to install from '{}'.", pathToUtf8(stagedDirectory));
        removeCreatedDirectory();
        return false;
    }
    if (!validateScanManifest(stagedDirectory, stagedFiles, nullptr)) {
        spdlog::error("Staged scan files do not match their manifest.");
        removeCreatedDirectory();
        return false;
    }

    ScanManifestData stagedManifest;
    const auto stagedManifestPath = stagedDirectory / "scan-manifest.json";
    if (!parseScanManifest(stagedManifestPath, stagedManifest)) {
        removeCreatedDirectory();
        return false;
    }
    std::set<std::string> previousNames;
    for (const auto& file : previousCandidates) {
        previousNames.insert(pathToUtf8(file.filename()));
    }

    const auto previousManifestPath = targetDirectory / "scan-manifest.json";
    const auto previousManifestStatus = fs::symlink_status(previousManifestPath, ec);
    if (ec == std::errc::no_such_file_or_directory ||
        (!ec && previousManifestStatus.type() == fs::file_type::not_found)) {
        ec.clear();
        if (jsonReexport && !previousCandidates.empty()) {
            spdlog::error("Refusing to replace unowned JSON batches in '{}'.", pathToUtf8(targetDirectory));
            return false;
        }
    }
    else if (ec || !fs::is_regular_file(previousManifestStatus)) {
        spdlog::error("Refusing to replace an unsafe prior scan manifest '{}'.",
            pathToUtf8(previousManifestPath));
        removeCreatedDirectory();
        return false;
    }
    else {
        ScanManifestData previousManifest;
        if (!parseScanManifest(previousManifestPath, previousManifest)) {
            removeCreatedDirectory();
            return false;
        }
        if (jsonReexport && (!previousManifest.archives.empty() ||
            !validateScanManifest(targetDirectory, previousCandidates, nullptr))) {
            spdlog::error("Refusing to replace incomplete or non-JSON-only exports in '{}'.",
                pathToUtf8(targetDirectory));
            return false;
        }
        previousCandidates.push_back(previousManifestPath);
        previousNames.insert("scan-manifest.json");
        for (const auto& archive : previousManifest.archives) {
            const auto previousArchivePath = targetDirectory / pathFromUtf8(archive.file);
            const auto archiveStatus = fs::symlink_status(previousArchivePath, ec);
            if (ec == std::errc::no_such_file_or_directory ||
                (!ec && archiveStatus.type() == fs::file_type::not_found)) {
                ec.clear();
                continue;
            }
            if (ec || !fs::is_regular_file(archiveStatus)) {
                spdlog::error("Refusing to replace unsafe prior metadata archive '{}'.",
                    pathToUtf8(previousArchivePath));
                removeCreatedDirectory();
                return false;
            }
            previousCandidates.push_back(previousArchivePath);
            previousNames.insert(archive.file);
        }
    }

    for (const auto& archive : stagedManifest.archives) {
        const auto stagedArchivePath = stagedDirectory / pathFromUtf8(archive.file);
        const auto targetArchivePath = targetDirectory / pathFromUtf8(archive.file);
        const auto targetStatus = fs::symlink_status(targetArchivePath, ec);
        if (ec == std::errc::no_such_file_or_directory ||
            (!ec && targetStatus.type() == fs::file_type::not_found)) {
            ec.clear();
        }
        else if (ec || !fs::is_regular_file(targetStatus) ||
            !previousNames.contains(archive.file)) {
            spdlog::error("Refusing to overwrite an unrelated metadata archive '{}'.",
                pathToUtf8(targetArchivePath));
            removeCreatedDirectory();
            return false;
        }
        stagedFiles.push_back(stagedArchivePath);
    }
    stagedFiles.push_back(stagedManifestPath);

    const fs::path backupDirectory = scanOutputIoPath(uniqueSiblingPath(targetDirectory, ".backup-"));
    fs::create_directory(backupDirectory, ec);
    if (ec) {
        spdlog::error("Cannot create output backup directory '{}': {}", pathToUtf8(backupDirectory), ec.message());
        removeCreatedDirectory();
        return false;
    }

    std::vector<fs::path> previousFiles;
    std::vector<fs::path> installedFiles;
    auto rollback = [&]() {
        bool rollbackFailed = false;
        for (const auto& installed : installedFiles) {
            std::error_code rollbackError;
            fs::remove(installed, rollbackError);
            if (rollbackError) {
                spdlog::error("Cannot remove incomplete output '{}': {}", pathToUtf8(installed), rollbackError.message());
                rollbackFailed = true;
            }
        }
        for (const auto& previous : previousFiles) {
            std::error_code rollbackError;
            fs::rename(scanOutputIoPath(backupDirectory / previous.filename()),
                scanOutputIoPath(previous), rollbackError);
            if (rollbackError) {
                spdlog::error("Cannot restore previous output '{}': {}", pathToUtf8(previous), rollbackError.message());
                rollbackFailed = true;
            }
        }
        if (rollbackFailed) {
            spdlog::error("Preserving output backup for recovery at '{}'.", pathToUtf8(backupDirectory));
        }
        else {
            std::error_code cleanupError;
            fs::remove_all(backupDirectory, cleanupError);
            if (cleanupError) {
                spdlog::warn("Cannot clean output backup '{}': {}", pathToUtf8(backupDirectory), cleanupError.message());
            }
        }
        removeCreatedDirectory();
    };

    for (const auto& previous : previousCandidates) {
        fs::rename(scanOutputIoPath(previous), scanOutputIoPath(backupDirectory / previous.filename()), ec);
        if (ec) {
            spdlog::error("Cannot preserve previous JSON output '{}': {}", pathToUtf8(previous), ec.message());
            rollback();
            return false;
        }
        previousFiles.push_back(previous);
    }

    for (const auto& stagedFile : stagedFiles) {
        const fs::path installed = targetDirectory / stagedFile.filename();
        const auto temporary = uniqueSiblingPath(targetDirectory, ".scan-install-");
        if (!fs::copy_file(stagedFile, temporary, fs::copy_options::none, ec) || ec) {
            spdlog::error("Cannot stage generated JSON output '{}': {}",
                pathToUtf8(installed), ec ? ec.message() : "temporary path already exists");
            rollback();
            return false;
        }
        if (!MediaConversionTask::InstallOutputFile(temporary, installed, false)) {
            std::error_code cleanupError;
            fs::remove(temporary, cleanupError);
            rollback();
            return false;
        }
        installedFiles.push_back(installed);
    }

    fs::remove_all(backupDirectory, ec);
    if (ec) {
        spdlog::warn("New JSON output installed, but old output cleanup failed for '{}': {}",
            pathToUtf8(backupDirectory), ec.message());
    }
    return true;
}

std::vector<fs::path> findJsonFiles(const fs::path& directory)
{
    std::vector<fs::path> files;
    std::error_code ec;
    if (!fs::is_directory(directory, ec) || ec) {
        return files;
    }

    for (const auto& entry : fs::directory_iterator(directory)) {
        if (!entry.is_regular_file() || MediaTrack::FileExtension(entry.path()) != u8".json") {
            continue;
        }
        auto filename = CommonUtils::path_to_utf8(entry.path().filename());
        std::ranges::transform(filename, filename.begin(), [](unsigned char ch) {
            return static_cast<char>(std::tolower(ch));
        });
        if (filename.starts_with("media_out_") &&
            !filename.ends_with("_error.json")) {
            files.push_back(entry.path());
        }
    }
    std::sort(files.begin(), files.end());
    return files;
}

std::map<std::string, MediaRecord> loadCatalogCache(
    const fs::path& directory, const fs::path& libraryRoot)
{
    std::map<std::string, MediaRecord> cache;
    const auto cacheDirectory = scanOutputIoPath(directory);
    const auto files = findJsonFiles(cacheDirectory);
    if (files.empty()) {
        validateScanManifest(cacheDirectory, files, nullptr);
        return cache;
    }

    const auto normalizedRoot = fs::absolute(libraryRoot).lexically_normal();
    const auto manifestPath = cacheDirectory / "scan-manifest.json";
    std::error_code manifestError;
    const auto manifestStatus = fs::symlink_status(manifestPath, manifestError);
    const bool manifestExists = !manifestError && fs::exists(manifestStatus);
    if (manifestError && manifestError != std::errc::no_such_file_or_directory) {
        spdlog::warn("Ignoring the incremental metadata cache because its manifest cannot be inspected.");
        return {};
    }

    AlbumCollection collection;
    auto allAlbums = std::make_shared<DirectoryContentEntryList>();
    ScanBatchFingerprints batchFingerprints;
    RunLogging::PhaseProgress reading("Reading previous catalog", files.size(), "files", "", "scan.preparation");
    for (const auto& file : files) {
        std::ifstream input(file, std::ios::binary);
        if (!input) {
            spdlog::warn("Ignoring the incremental metadata cache because '{}' could not be read.",
                pathToUtf8(file));
            return {};
        }
        const std::istreambuf_iterator<char> end;
        std::string contents(std::istreambuf_iterator<char>(input), end);
        if (input.bad()) {
            spdlog::warn("Ignoring the incremental metadata cache because '{}' could not be read completely.",
                pathToUtf8(file));
            return {};
        }
        auto albums = collection.LoadAlbumsFromJSON(file, contents);
        if (!albums) {
            spdlog::warn("Ignoring the incremental metadata cache because '{}' could not be read.",
                pathToUtf8(file));
            return {};
        }
        if (manifestExists) {
            const auto digest = sha256Text(contents);
            if (!digest) {
                spdlog::warn("Ignoring the incremental metadata cache because '{}' could not be hashed.",
                    pathToUtf8(file));
                return {};
            }
            batchFingerprints.emplace(pathToUtf8(file.filename()),
                ScanBatchFingerprint{ static_cast<std::uintmax_t>(contents.size()), *digest });
        }
        allAlbums->insert(allAlbums->end(),
            std::make_move_iterator(albums->begin()), std::make_move_iterator(albums->end()));
        reading.Advance();
    }
    reading.Finish();
    if (!validateScanManifest(cacheDirectory, files, allAlbums.get(),
            manifestExists ? &batchFingerprints : nullptr)) {
        spdlog::warn("Ignoring the incremental metadata cache because its scan manifest is incomplete.");
        return {};
    }
    if (!collection.ReassembleAlbums(allAlbums)) {
        spdlog::warn("Ignoring the incremental metadata cache because its albums are incomplete.");
        return {};
    }
    for (auto& album : *allAlbums) {
        for (auto& track : album.trackList) {
            if (!track.catalogRecord || !track.libraryRoot ||
                fs::absolute(*track.libraryRoot).lexically_normal() != normalizedRoot) {
                spdlog::warn("Ignoring the incremental metadata cache because its library identity does not match.");
                return {};
            }
            const auto sourcePath = fs::absolute(
                album.path.path() / track.trackPath).lexically_normal();
            if (!cache.emplace(pathToUtf8(sourcePath), std::move(*track.catalogRecord)).second) {
                spdlog::warn("Ignoring the incremental metadata cache because it contains duplicate file identities.");
                return {};
            }
        }
    }
    return cache;
}

bool validateCatalogExport(const fs::path& directory, const fs::path& database,
    const CatalogLibraryInfo& library, std::string_view storageKind, bool reexport)
{
    ScanManifestData manifest;
    if (!parseScanManifest(directory / "scan-manifest.json", manifest)) return false;
    const auto& runId = reexport ? manifest.producingCatalogRunId : manifest.id;
    if (runId.empty()) {
        spdlog::error("Catalog re-export has no verifiable producing run.");
        return false;
    }
    if (!CatalogDatabase::VerifyCommittedRun(database, library.libraryUid, runId, storageKind)) return false;
    const auto files = findJsonFiles(directory);
    AlbumCollection collection;
    auto albums = std::make_shared<DirectoryContentEntryList>();
    for (const auto& file : files) {
        auto batch = collection.LoadAlbumsFromJSON(file);
        if (!batch) {
            spdlog::error("Catalog export batch '{}' is not valid album metadata.", pathToUtf8(file));
            return false;
        }
        albums->insert(albums->end(),
            std::make_move_iterator(batch->begin()), std::make_move_iterator(batch->end()));
    }
    if (!validateScanManifest(directory, files, albums.get())) return false;
    if (!albums->empty() && !collection.ReassembleAlbums(albums)) {
        spdlog::error("Catalog export contains incomplete or inconsistent album fragments.");
        return false;
    }
    std::cout << "Validated JSON batches, manifest hashes, records, and album fragments: "
        << (runId == library.latestFullRunId ? "current snapshot" : "older snapshot") << " [" << runId << "].\n";
    return true;
}

// Merges the staged batches checkpointed by earlier sessions of a scan job (F-014) into cache.
// Checkpoint files are named s<session>-b<batch>-p<part>.json; parts of one batch may hold album fragments.
// Unreadable or inconsistent batches are skipped: they are simply scanned again.
std::size_t loadScanCheckpoint(const std::string& jobId, const fs::path& libraryRoot,
    std::map<std::string, MediaRecord>& cache)
{
    std::error_code ec;
    const auto directory = Jobs::ScanCheckpointDirectory(jobId);
    std::map<std::string, std::vector<fs::path>> batches;
    for (fs::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
        const auto name = pathToUtf8(it->path().filename());
        const auto part = name.rfind("-p");
        if (!name.ends_with(".json") || part == std::string::npos) continue;
        batches[name.substr(0, part)].push_back(it->path());
    }
    const auto normalizedRoot = fs::absolute(libraryRoot).lexically_normal();
    RunLogging::PhaseProgress restoring("Restoring saved scan records", std::nullopt,
        "records", "", "scan.preparation");
    restoring.SetDetail("Reading saved batches");
    std::size_t records = 0;
    for (auto& [batch, files] : batches) {
        std::sort(files.begin(), files.end());
        AlbumCollection collection;
        auto albums = std::make_shared<DirectoryContentEntryList>();
        bool usable = true;
        for (const auto& file : files) {
            auto loaded = collection.LoadAlbumsFromJSON(file);
            if (!loaded) {
                usable = false;
                break;
            }
            albums->insert(albums->end(),
                std::make_move_iterator(loaded->begin()), std::make_move_iterator(loaded->end()));
        }
        if (!usable || !collection.ReassembleAlbums(albums)) {
            spdlog::warn("Ignoring unreadable scan checkpoint batch '{}'.", batch);
            continue;
        }
        std::vector<std::pair<std::string, MediaRecord>> batchRecords;
        for (auto& album : *albums) {
            for (auto& track : album.trackList) {
                if (!track.catalogRecord || !track.libraryRoot ||
                    fs::absolute(*track.libraryRoot).lexically_normal() != normalizedRoot) {
                    usable = false;
                    break;
                }
                batchRecords.emplace_back(pathToUtf8(fs::absolute(album.path.path() / track.trackPath)
                    .lexically_normal()), std::move(*track.catalogRecord));
            }
        }
        if (!usable) {
            spdlog::warn("Ignoring scan checkpoint batch '{}' of a different library.", batch);
            continue;
        }
        for (auto& [key, record] : batchRecords) {
            cache.insert_or_assign(std::move(key), std::move(record));
            ++records;
            restoring.Advance();
        }
    }
    restoring.SetDetail("Reading completed tracks from the job journal");
    std::set<std::string> journalTracks;
    Jobs::LoadJournal(jobId, false, [&](const std::string& relative, const rapidjson::Value& document) {
        const auto source = pathFromUtf8(relative);
        if (source.empty() || source.has_root_path() ||
            std::ranges::any_of(source, [](const auto& component) { return component == ".."; })) return;
        if (auto record = ParseMediaRecord(document)) {
            cache.insert_or_assign(pathToUtf8((normalizedRoot / source).lexically_normal()), std::move(*record));
            journalTracks.insert(relative);
            restoring.Advance();
        }
        else {
            // A newer unusable entry must not expose an older version of the same track.
            cache.erase(pathToUtf8((normalizedRoot / source).lexically_normal()));
            journalTracks.erase(relative);
            spdlog::warn("Ignoring invalid saved scan record '{}'; the track will be read again.", relative);
        }
    });
    restoring.Finish();
    return records + journalTracks.size();
}

// Copies the staged JSON parts of one completed batch into the job checkpoint (temporary + rename).
bool saveScanCheckpoint(const std::string& jobId, std::size_t session, std::size_t batch,
    const std::vector<fs::path>& parts)
{
    std::error_code ec;
    const auto directory = Jobs::ScanCheckpointDirectory(jobId);
    fs::create_directories(directory, ec);
    if (ec) return false;
    const auto padded = [](std::size_t value, std::size_t width) {
        auto text = std::to_string(value);
        return text.size() < width ? std::string(width - text.size(), '0') + text : text;
    };
    for (std::size_t index = 0; index < parts.size(); ++index) {
        const auto name = "s" + padded(session, 4) + "-b" + padded(batch, 6) +
            "-p" + padded(index + 1, 4) + ".json";
        const auto temporary = directory / (name + ".tmp");
        fs::copy_file(parts[index], temporary, fs::copy_options::overwrite_existing, ec);
        if (!ec) fs::rename(temporary, directory / name, ec);
        if (ec) {
            fs::remove(temporary, ec);
            return false;
        }
    }
    return true;
}

fs::path configuredCatalogDirectory(const fs::path& outputRoot, const fs::path& name)
{
    const auto directory = scanOutputIoPath(OutputLayout::Catalog(outputRoot, name));
    std::error_code ec;
    const auto status = fs::symlink_status(directory, ec);
    if (ec && ec != std::errc::no_such_file_or_directory) {
        throw fs::filesystem_error("Cannot inspect catalog directory", directory, ec);
    }
    if (fs::exists(status)) {
        return directory;
    }

    const auto legacy = scanOutputIoPath(outputRoot / name);
    ec.clear();
    const bool legacyExists = fs::is_directory(legacy, ec);
    if (ec && ec != std::errc::no_such_file_or_directory) {
        throw fs::filesystem_error("Cannot inspect legacy catalog directory", legacy, ec);
    }
    if (legacyExists) {
        spdlog::warn("Using legacy catalog directory '{}'; run option 2 to create catalog JSON in '{}'.",
            pathToUtf8(legacy), pathToUtf8(directory));
        return legacy;
    }

    return directory;
}

fs::path sharedCatalogDatabasePath(const AppSettingsJson& settings)
{
    if (!settings.CatalogDatabasePath.empty()) {
        return pathFromUtf8(settings.CatalogDatabasePath);
    }
    return PlatformUtils::UserConfigDirectory() / "catalog.sqlite";
}

std::string catalogExtractionFingerprint(const AppSettingsJson& settings)
{
    // Bump the reader revision when the same inputs would produce different records.
    const auto& ffmpeg = settings.FFmpeg;
    return spdlog::fmt_lib::format("reader=3;probe={};duration={};truePeak={};silence={}",
        ffmpeg.ProbeSizeBytes, ffmpeg.ProbeAnalyzeDurationMicroseconds,
        ffmpeg.AnalysisTruePeak, ffmpeg.AnalysisSilenceThresholdDbfs);
}

std::vector<fs::path> findConfiguredJsonFiles(
    const std::vector<MediaDirectoryElement>& mediaList,
    const fs::path& outputRoot)
{
    std::vector<fs::path> files;
    for (const auto& mediaEntry : mediaList) {
        const auto name = mediaEntry.mediaName && !mediaEntry.mediaName->empty()
            ? *mediaEntry.mediaName : directoryNameUtf8(pathFromUtf8(mediaEntry.mediaPath));
        const auto jsonFiles = findJsonFiles(configuredCatalogDirectory(outputRoot, pathFromUtf8(name)));
        files.insert(files.end(), jsonFiles.begin(), jsonFiles.end());
    }
    return files;
}

struct CatalogInventoryEntry
{
    struct Conflict {
        std::string libraryUid;
        std::string name;
        fs::path sourcePath;
        bool active{ false };
    };

    std::string name;
    std::string libraryUid;
    fs::path sourcePath;
    fs::path catalogPath;
    std::string status;
    std::string reason;
    std::string contentKey;
    std::string lifecycleState;
    std::string configuredState;
    std::string latestFullRunUtc;
    std::vector<Conflict> conflicts;
    std::uint64_t generation{ 0 };
    bool active{ false };
    std::size_t albumCount{ 0 };
    std::size_t trackCount{ 0 };
};

std::string normalizedCatalogPath(const fs::path& path)
{
    std::error_code ec;
    auto normalized = fs::weakly_canonical(path, ec);
    if (ec) {
        ec.clear();
        normalized = fs::absolute(path, ec);
    }
    if (ec) normalized = path;
    auto value = pathToUtf8(normalized.lexically_normal());
#ifdef _WIN32
    std::ranges::transform(value, value.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
#endif
    return value;
}

// Source root recorded by the scan that produced a catalog folder; empty when unknown.
fs::path scanReportSourceRoot(const fs::path& catalogPath)
{
    const auto path = catalogPath / "scan-report.json";
    std::error_code ec;
    if (!fs::is_regular_file(fs::symlink_status(path, ec)) || ec) return {};
    std::ifstream input(path, std::ios::binary);
    if (!input) return {};
    rapidjson::Document report;
    rapidjson::IStreamWrapper stream(input);
    report.ParseStream(stream);
    if (report.HasParseError() || !report.IsObject() || !report.HasMember("sourceRoot") ||
        !report["sourceRoot"].IsString() || report["sourceRoot"].GetStringLength() == 0) {
        return {};
    }
    return pathFromUtf8(std::string(report["sourceRoot"].GetString(), report["sourceRoot"].GetStringLength()));
}

std::string catalogSourceKey(const fs::path& path)
{
    return path.empty() ? std::string{} : normalizedCatalogPath(scanOutputIoPath(path));
}

struct ResolvedCatalog
{
    std::string name;
    fs::path sourcePath;
    fs::path catalogPath;
    bool active{ false };
    // True when the folder was linked through its scan report rather than the collection name.
    bool matchedBySource{ false };
};

struct CatalogResolution
{
    std::vector<ResolvedCatalog> configured;
    // Catalog folders under catalog-json that no configured collection uses.
    std::vector<fs::path> unclaimed;
};

std::string configuredCatalogName(const MediaDirectoryElement& library)
{
    return library.mediaName && !library.mediaName->empty()
        ? *library.mediaName : directoryNameUtf8(pathFromUtf8(library.mediaPath));
}

// Maps configured collections to catalog folders. A collection uses catalog-json/<name> when present;
// otherwise an unclaimed folder whose scan report records the collection's source (for example a
// folder-named catalog written by a worker or CLI scan of that source). Each folder is claimed once.
CatalogResolution resolveConfiguredCatalogs(
    const fs::path& outputRoot, const std::vector<MediaDirectoryElement>& libraries)
{
    CatalogResolution resolution;
    std::vector<fs::path> folders;
    const auto catalogRoot = scanOutputIoPath(outputRoot / "catalog-json");
    std::error_code ec;
    if (!outputRoot.empty() && fs::is_directory(catalogRoot, ec) && !ec) {
        for (fs::directory_iterator it(catalogRoot, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code entryError;
            if (it->is_symlink(entryError) || entryError || !it->is_directory(entryError) || entryError) continue;
            folders.push_back(it->path());
        }
    }
    if (ec) spdlog::warn("Cannot enumerate catalog folders '{}': {}.", pathToUtf8(catalogRoot), ec.message());
    std::ranges::sort(folders);

    std::set<std::string> claimed;
    std::vector<std::size_t> unresolved;
    for (const auto& library : libraries) {
        if (library.mediaPath.empty() && (!library.mediaName || library.mediaName->empty())) continue;
        const auto name = configuredCatalogName(library);
        if (name.empty()) continue;
        const auto catalogPath = scanOutputIoPath(OutputLayout::Catalog(outputRoot, pathFromUtf8(name)));
        claimed.insert(normalizedCatalogPath(catalogPath));
        std::error_code statusError;
        const bool exists = fs::exists(fs::symlink_status(catalogPath, statusError));
        std::error_code legacyError;
        const bool legacy = fs::is_directory(scanOutputIoPath(outputRoot / pathFromUtf8(name)), legacyError);
        if (!exists && !legacy && !library.mediaPath.empty()) unresolved.push_back(resolution.configured.size());
        resolution.configured.push_back({ name, pathFromUtf8(library.mediaPath), catalogPath, library.isActive });
    }

    std::vector<std::pair<fs::path, std::string>> candidates;
    for (const auto& folder : folders) {
        if (claimed.contains(normalizedCatalogPath(folder))) continue;
        const auto sourceRoot = scanReportSourceRoot(folder);
        if (!sourceRoot.empty()) candidates.emplace_back(folder, catalogSourceKey(sourceRoot));
    }
    for (const auto index : unresolved) {
        auto& entry = resolution.configured[index];
        const auto sourceKey = catalogSourceKey(entry.sourcePath);
        const auto sourceFolderName = directoryNameUtf8(entry.sourcePath);
        const std::pair<fs::path, std::string>* match = nullptr;
        for (const auto& candidate : candidates) {
            if (candidate.second != sourceKey || claimed.contains(normalizedCatalogPath(candidate.first))) continue;
            if (!match || pathToUtf8(candidate.first.filename()) == sourceFolderName) match = &candidate;
            if (pathToUtf8(candidate.first.filename()) == sourceFolderName) break;
        }
        if (!match) continue;
        claimed.insert(normalizedCatalogPath(match->first));
        entry.catalogPath = match->first;
        entry.matchedBySource = true;
    }

    for (const auto& folder : folders) {
        if (!claimed.contains(normalizedCatalogPath(folder))) resolution.unclaimed.push_back(folder);
    }
    return resolution;
}

void writeCatalogInventoryRecord(std::ostream& output, const CatalogInventoryEntry& entry)
{
    const auto sourcePath = pathToUtf8(entry.sourcePath);
    const auto catalogPath = pathToUtf8(entry.catalogPath);
    rapidjson::StringBuffer buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    writer.StartObject();
    writer.Key("name"); writer.String(entry.name.data(), static_cast<rapidjson::SizeType>(entry.name.size()));
    if (!entry.libraryUid.empty()) {
        writer.Key("libraryId");
        writer.String(entry.libraryUid.data(), static_cast<rapidjson::SizeType>(entry.libraryUid.size()));
    }
    writer.Key("sourcePath"); writer.String(sourcePath.data(), static_cast<rapidjson::SizeType>(sourcePath.size()));
    writer.Key("catalogPath"); writer.String(catalogPath.data(), static_cast<rapidjson::SizeType>(catalogPath.size()));
    writer.Key("status"); writer.String(entry.status.data(), static_cast<rapidjson::SizeType>(entry.status.size()));
    writer.Key("reason"); writer.String(entry.reason.data(), static_cast<rapidjson::SizeType>(entry.reason.size()));
    writer.Key("contentKey"); writer.String(entry.contentKey.data(), static_cast<rapidjson::SizeType>(entry.contentKey.size()));
    writer.Key("active"); writer.Bool(entry.active);
    writer.Key("albumCount"); writer.Uint64(entry.albumCount);
    writer.Key("trackCount"); writer.Uint64(entry.trackCount);
    writer.Key("generation"); writer.Uint64(entry.generation);
    writer.Key("lifecycleState"); writer.String(entry.lifecycleState.data(),
        static_cast<rapidjson::SizeType>(entry.lifecycleState.size()));
    writer.Key("configuredState"); writer.String(entry.configuredState.data(),
        static_cast<rapidjson::SizeType>(entry.configuredState.size()));
    writer.Key("lastFullRunUtc"); writer.String(entry.latestFullRunUtc.data(),
        static_cast<rapidjson::SizeType>(entry.latestFullRunUtc.size()));
    writer.Key("conflicts"); writer.StartArray();
    for (const auto& conflict : entry.conflicts) {
        const auto conflictPath = pathToUtf8(conflict.sourcePath);
        writer.StartObject();
        writer.Key("libraryId"); writer.String(conflict.libraryUid.data(),
            static_cast<rapidjson::SizeType>(conflict.libraryUid.size()));
        writer.Key("name"); writer.String(conflict.name.data(),
            static_cast<rapidjson::SizeType>(conflict.name.size()));
        writer.Key("sourcePath"); writer.String(conflictPath.data(),
            static_cast<rapidjson::SizeType>(conflictPath.size()));
        writer.Key("enabled"); writer.Bool(conflict.active);
        writer.EndObject();
    }
    writer.EndArray();
    writer.EndObject();
    output.write(buffer.GetString(), static_cast<std::streamsize>(buffer.GetSize()));
    output.put('\n');
}

}

namespace
{
enum class MenuConfirmation { Run, Back, Exit, Error };
constexpr int ReturnToMenu = -2;

struct ManualOperationSummary {
    const char* unit{ "work items" };
    std::size_t completed{ 0 };
    ConversionProgress conversion;
    std::vector<fs::path> outputs;
    std::string outputDescription;
    bool started{ false };
    bool reviewStopped{ false };
    // Set when a pause request stopped the run; the job stays resumable.
    std::string pausedJob;
    std::vector<fs::path> notStarted;
    std::size_t quarantinedAlbums{ 0 };
    std::size_t skippedDuplicatePairs{ 0 };
    std::chrono::steady_clock::time_point startTime;

    void Start()
    {
        started = true;
        startTime = std::chrono::steady_clock::now();
    }

    void Print(int result) const
    {
        const auto totalCompleted = completed + conversion.converted;
        const char* status = !pausedJob.empty() ? "Paused" : result == 0 ? (reviewStopped ? "Stopped by user" : "Completed") :
            totalCompleted != 0 || conversion.copied != 0 ? "Partially completed" : "Failed";
        const auto elapsed = started ? std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - startTime).count() : 0;
        std::cout << "\nCompletion summary: " << status
            << "\n  Completed: " << totalCompleted << ' ' << unit
            << "; copied: " << conversion.copied << " files unchanged"
            << "; failed: " << (conversion.failed != 0 ? conversion.failed : (result == 0 ? 0 : 1))
            << (conversion.failed != 0 ? " files" : started ? " work items" : " preflight checks");
        if (conversion.upToDate != 0) {
            std::cout << "; up to date (kept): " << conversion.upToDate << " files";
        }
        std::cout << "\n  Elapsed: " << elapsed << " ms\n";
        for (const auto& output : outputs) {
            std::cout << "  Output location: " << pathToUtf8(output) << '\n';
        }
        if (!outputDescription.empty()) {
            std::cout << "  Output: " << outputDescription << '\n';
        }
        if (quarantinedAlbums || skippedDuplicatePairs) {
            std::cout << "  Albums copied to quarantine: " << quarantinedAlbums
                << "; pairs skipped after quarantine: " << skippedDuplicatePairs << '\n';
        }
        if (!started) {
            std::cout << "  No action was started.\n";
        }
        else if (!pausedJob.empty()) {
            std::cout << "  Paused job " << pausedJob << ". Completed outputs are verified and kept.\n"
                "  Continue in More tools > Unfinished work or: AudioLibraryToolkit resume " << pausedJob << '\n';
            for (const auto& library : notStarted) {
                std::cout << "  Not started: " << pathToUtf8(library)
                          << " (run the option again afterwards; update mode keeps finished libraries)\n";
            }
        }
        else if (result != 0 && conversion.failed != 0) {
            std::cout << "  Failed files were recorded in each library's conversion-audit.json; "
                "all other files were processed.\n"
                "  Successful outputs are verified and kept; fix the failed sources and run again in update mode.\n";
        }
        else if (result != 0) {
            std::cout << "  Stopped at the first error; unattempted work is not counted as failed.\n"
                "  Failure does not imply rollback of the whole operation; inspect outputs and errors above.\n";
        }
    }
};

std::string trimMenuResponse(const std::string& response)
{
    const auto first = response.find_first_not_of(" \t\r");
    const auto last = response.find_last_not_of(" \t\r");
    return first == std::string::npos ? std::string{} : response.substr(first, last - first + 1);
}

MenuConfirmation ConfirmManualAction(const char* runToken, const char* cancellationMessage)
{
    std::cout << "\nPreview only; no output has been written. File state may change before execution.\n"
        << "Type " << runToken << " to run, BACK for the menu, EXIT to quit,\n"
        "or press Enter to cancel [Cancel]: " << std::flush;
    std::string response;
    if (!std::getline(std::cin, response)) {
        if (!std::cin.eof()) {
            spdlog::error("Cannot read operation preview confirmation.");
            return MenuConfirmation::Error;
        }
    }
    else {
        response = trimMenuResponse(response);
        if (response == runToken) {
            return MenuConfirmation::Run;
        }
        if (response == "BACK") {
            std::cout << "Back to menu. No action was started.\n";
            return MenuConfirmation::Back;
        }
    }
    std::cout << cancellationMessage << '\n';
    return MenuConfirmation::Exit;
}

MenuConfirmation ConfirmPreview()
{
    return ConfirmManualAction("RUN", "Cancelled. No action was started.");
}

MenuConfirmation ConfirmRemovalApproval()
{
    std::cout << "\nThis full scan would remove a large portion of the current catalog.\n"
        "Type REMOVE to authorize this catalog reconciliation, BACK for the menu,\n"
        "or EXIT/Enter to cancel without changing catalog rows: " << std::flush;
    std::string response;
    if (!std::getline(std::cin, response)) {
        if (!std::cin.eof()) {
            spdlog::error("Cannot read mass-removal confirmation.");
            return MenuConfirmation::Error;
        }
        std::cout << "Cancelled. No catalog rows were changed.\n";
        return MenuConfirmation::Exit;
    }
    response = trimMenuResponse(response);
    if (response == "REMOVE") return MenuConfirmation::Run;
    if (response == "BACK") {
        std::cout << "Back to menu. No catalog rows were changed.\n";
        return MenuConfirmation::Back;
    }
    std::cout << "Cancelled. No catalog rows were changed.\n";
    return MenuConfirmation::Exit;
}

int cancelledMenuResult(MenuConfirmation confirmation)
{
    return confirmation == MenuConfirmation::Back ? ReturnToMenu :
        confirmation == MenuConfirmation::Error ? 1 : 0;
}

std::string trimMenuResponse(const std::string& response);

MenuConfirmation SelectDuplicateCatalogs(const std::vector<CatalogInventoryEntry>& entries,
    std::vector<CatalogInventoryEntry>& selected)
{
    std::vector<std::size_t> readyEntries;
    std::vector<bool> checked(entries.size(), false);
    std::cout << "\nAvailable scanned collections for duplicate matching\n"
        "Only complete, validated catalogs can be selected. A new scan appears here when option 3 is opened again.\n";
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const auto& entry = entries[i];
        const bool ready = entry.status == "ready";
        std::cout << "  ";
        if (ready) {
            readyEntries.push_back(i);
            checked[i] = entry.active;
            std::cout << readyEntries.size() << " [" << (checked[i] ? 'x' : ' ') << "] ";
        }
        else {
            std::cout << "- [ ] ";
        }
        std::cout << entry.name << " - " << entry.status;
        if (entry.albumCount > 0) {
            std::cout << " (" << entry.albumCount << " albums, " << entry.trackCount << " tracks)";
        }
        if (!entry.reason.empty()) std::cout << " - " << entry.reason;
        std::cout << '\n';
    }
    if (readyEntries.empty()) {
        std::cout << "No ready catalogs. Scan a collection with option 2, then return to option 3.\n";
        return MenuConfirmation::Back;
    }

    for (;;) {
        std::cout << "Toggle collection numbers, ALL, NONE, RUN, BACK or EXIT: " << std::flush;
        std::string input;
        if (!std::getline(std::cin, input)) {
            if (std::cin.eof()) return MenuConfirmation::Exit;
            spdlog::error("Cannot read duplicate collection selection.");
            return MenuConfirmation::Error;
        }
        input = trimMenuResponse(input);
        std::ranges::transform(input, input.begin(), [](unsigned char ch) {
            return static_cast<char>(std::toupper(ch));
        });
        if (input == "BACK") return MenuConfirmation::Back;
        if (input == "EXIT") return MenuConfirmation::Exit;
        if (input == "ALL" || input == "NONE") {
            std::fill(checked.begin(), checked.end(), input == "ALL");
        }
        else if (input == "RUN") {
            selected.clear();
            for (std::size_t number = 0; number < readyEntries.size(); ++number) {
                if (checked[readyEntries[number]]) selected.push_back(entries[readyEntries[number]]);
            }
            if (selected.empty()) {
                std::cout << "Select at least one ready collection, or type BACK.\n";
                continue;
            }
            return MenuConfirmation::Run;
        }
        else {
            std::istringstream values(input);
            std::size_t number = 0;
            bool valid = true;
            bool any = false;
            while (values >> number) {
                any = true;
                if (number == 0 || number > readyEntries.size()) {
                    valid = false;
                    break;
                }
                checked[readyEntries[number - 1]] = !checked[readyEntries[number - 1]];
            }
            values >> std::ws;
            if (!valid || !any || !values.eof()) {
                std::cout << "Enter ready collection numbers, ALL, NONE, RUN, BACK or EXIT.\n";
                continue;
            }
        }
        for (std::size_t number = 0; number < readyEntries.size(); ++number) {
            std::cout << "  " << number + 1 << " [" << (checked[readyEntries[number]] ? 'x' : ' ') << "] "
                << entries[readyEntries[number]].name << '\n';
        }
    }
}

MenuConfirmation ReadManualSetting(const char* prompt, std::string& response, bool uppercase = true)
{
    std::cout << prompt << std::flush;
    if (!std::getline(std::cin, response)) {
        if (!std::cin.eof()) {
            spdlog::error("Cannot read operation settings.");
            return MenuConfirmation::Error;
        }
        std::cout << "Cancelled. No action was started.\n";
        return MenuConfirmation::Exit;
    }
    response = trimMenuResponse(response);
    auto command = response;
    std::transform(command.begin(), command.end(), command.begin(),
        [](unsigned char character) { return static_cast<char>(std::toupper(character)); });
    if (uppercase) response = command;
    if (command == "BACK") {
        std::cout << "Back to menu. No action was started.\n";
        return MenuConfirmation::Back;
    }
    if (command == "EXIT") {
        std::cout << "Cancelled. No action was started.\n";
        return MenuConfirmation::Exit;
    }
    return MenuConfirmation::Run;
}

MenuConfirmation ConfigureManualMp3(ConversionOptions& options, bool& overwrite)
{
    if (options.mp3Quality < 0) options.mp3Quality = AppSettingsJson::AppSetting()->FFmpeg.Mp3.VbrQuality;
    std::cout << "\nMP3 settings: Enter keeps the defaults; BACK returns to the menu; EXIT quits.\n";
    for (;;) {
        std::string response;
        const auto prompt = "VBR quality [" + std::to_string(options.mp3Quality) +
            "] (0 = highest, 9 = smallest): ";
        const auto choice = ReadManualSetting(prompt.c_str(), response);
        if (choice != MenuConfirmation::Run) {
            return choice;
        }
        if (response.empty()) {
            break;
        }
        if (response.size() == 1 && response[0] >= '0' && response[0] <= '9') {
            options.mp3Quality = response[0] - '0';
            break;
        }
        std::cout << "Invalid quality. Enter one number from 0 to 9.\n";
    }
    const auto readBoolean = [](const char* prompt, bool& value) {
        for (;;) {
            std::string response;
            const auto choice = ReadManualSetting(prompt, response);
            if (choice != MenuConfirmation::Run) {
                return choice;
            }
            if (response.empty()) return MenuConfirmation::Run;
            if (response == "NO") {
                value = false;
                return MenuConfirmation::Run;
            }
            if (response == "YES") {
                value = true;
                return MenuConfirmation::Run;
            }
            std::cout << "Invalid selection. Enter YES or NO.\n";
        }
    };
    const auto downmix = readBoolean(options.downmixToStereo
        ? "Allow multichannel audio to be downmixed to stereo [YES] (YES/NO): "
        : "Allow multichannel audio to be downmixed to stereo [NO] (YES/NO): ", options.downmixToStereo);
    if (downmix != MenuConfirmation::Run) {
        return downmix;
    }
    const auto replace = readBoolean(
        "Overwrite existing MP3, metadata sidecars and companions [NO] (YES/NO): ", overwrite);
    return replace;
}

// Offered only when existing destinations would otherwise block the run.
bool ConfirmMenuUpdate(MenuConfirmation& choice)
{
    std::cout << "\nThe output already contains planned destinations. UPDATE keeps only destinations verified by\n"
        "a matching conversion manifest, source snapshot and output snapshot; changed files are rebuilt.\n";
    std::string response;
    choice = ReadManualSetting("Type UPDATE to continue in update mode, or press Enter to stop: ", response);
    return choice == MenuConfirmation::Run && response == "UPDATE";
}

MenuConfirmation ResolveMenuUnverifiedOutputs(
    const std::vector<FolderConversionPlan>& plans, ConversionOptions& options)
{
    std::size_t unverified = 0;
    std::size_t profileMismatches = 0;
    for (const auto& plan : plans) {
        unverified += plan.unverifiedOutputs.size();
        profileMismatches += plan.profileMismatches.size();
    }
    if (unverified == 0) return MenuConfirmation::Run;

    std::cout << "\nUpdate found " << unverified << " existing output(s) without verifiable current state";
    if (profileMismatches != 0) {
        std::cout << ", including " << profileMismatches << " created with a different conversion profile";
    }
    std::cout << ". Choose once for all libraries:\n"
        "  REBUILD - convert and replace these outputs after each replacement succeeds.\n"
        "  KEEP    - leave them unchanged and mark them unverified in the audit.\n"
        "Neither choice deletes orphan outputs; source libraries remain read-only.\n";
    for (const auto& plan : plans) {
        for (const auto& relative : plan.unverifiedOutputs) {
            std::cout << "  " << pathToUtf8(plan.output / relative) << '\n';
        }
    }
    for (;;) {
        std::string response;
        const auto choice = ReadManualSetting("Choose REBUILD or KEEP: ", response);
        if (choice != MenuConfirmation::Run) return choice;
        if (response == "REBUILD") {
            options.updateUnverifiedOutputPolicy = UpdateUnverifiedOutputPolicy::Rebuild;
            return MenuConfirmation::Run;
        }
        if (response == "KEEP") {
            options.updateUnverifiedOutputPolicy = UpdateUnverifiedOutputPolicy::Keep;
            return MenuConfirmation::Run;
        }
        std::cout << "Invalid selection. Enter REBUILD or KEEP.\n";
    }
}

fs::path absoluteDisplayPath(const fs::path& path)
{
    return fs::absolute(path).lexically_normal();
}

const char* sidecarFormatName(MetadataSidecarFormat format)
{
    return format == MetadataSidecarFormat::Both ? "binary and JSON (.flac-metadata, .flac-metadata.json)" :
        format == MetadataSidecarFormat::Json ? "JSON (.flac-metadata.json)" :
        format == MetadataSidecarFormat::Binary ? "binary (.flac-metadata)" : "none";
}

// Applies MetadataSidecars from the configuration; an optional policy asks the user (default YES).
MenuConfirmation ConfigureMenuSidecars(ConversionOptions& options)
{
    const auto settings = AppSettingsJson::AppSetting();
    const MetadataSidecarSettings sidecars = settings ? settings->MetadataSidecars : MetadataSidecarSettings{};
    const auto policy = sidecars.PolicyFor(options.target);
    std::string error;
    options.sidecarFormat = sidecars.Resolve(options.target, false, error).value_or(MetadataSidecarFormat::None);
    if (policy != MetadataSidecarPolicy::Optional) {
        return MenuConfirmation::Run;
    }
    for (;;) {
        std::string response;
        const std::string prompt = std::string("Write original-metadata sidecars, format ") +
            sidecarFormatName(sidecars.Format) + " [YES] (YES/NO): ";
        const auto choice = ReadManualSetting(prompt.c_str(), response);
        if (choice != MenuConfirmation::Run) {
            return choice;
        }
        if (response.empty() || response == "YES") {
            return MenuConfirmation::Run;
        }
        if (response == "NO") {
            options.sidecarFormat = MetadataSidecarFormat::None;
            return MenuConfirmation::Run;
        }
        std::cout << "Invalid selection. Enter YES or NO.\n";
    }
}

const char* catalogProfileName(std::string_view tier)
{
    return tier == "analysis" || tier == "analyze" ? "Analyze" :
        tier == "integrity" || tier == "verify" ? "Verify" :
        tier == "advanced" ? "Advanced" : "Standard";
}

MenuConfirmation ChooseCatalogLibraries(const std::vector<MediaDirectoryElement>& configured,
    std::vector<MediaDirectoryElement>& selected)
{
    for (std::size_t index = 0; index < configured.size(); ++index) {
        const auto& library = configured[index];
        if (library.mediaPath.empty()) continue;
        std::cout << "  " << index + 1 << " - " << library.outputName()
            << (library.isActive ? "" : " [inactive]") << ": " << library.mediaPath << '\n';
    }
    for (;;) {
        std::string response;
        const auto choice = ReadManualSetting(
            "Enter library numbers separated by spaces, ACTIVE for defaults, or Enter to keep the selection: ",
            response);
        if (choice != MenuConfirmation::Run || response.empty()) return choice;
        std::vector<MediaDirectoryElement> selection;
        if (response == "ACTIVE") {
            for (const auto& library : configured) {
                if (library.isActive) selection.push_back(library);
            }
        }
        else {
            std::istringstream input(response);
            std::set<std::size_t> numbers;
            for (std::string token; input >> token;) {
                std::size_t index = 0;
                const auto end = token.data() + token.size();
                const auto parsed = std::from_chars(token.data(), end, index);
                if (parsed.ec != std::errc{} || parsed.ptr != end || index == 0 ||
                    index > configured.size() || configured[index - 1].mediaPath.empty() ||
                    !numbers.insert(index).second) {
                    selection.clear();
                    break;
                }
                selection.push_back(configured[index - 1]);
            }
        }
        if (!selection.empty()) {
            selected = std::move(selection);
            std::cout << "  Selected libraries: " << selected.size() << '\n';
            return MenuConfirmation::Run;
        }
        std::cout << "Select at least one library using distinct listed numbers.\n";
    }
}

MenuConfirmation ConfigureMenuCatalog(std::string& tier, MetadataSidecarFormat& archiveFormat, bool& exportJson,
    bool& fullRescan, std::map<std::string, bool>& groupOverrides,
    const std::vector<MediaDirectoryElement>& configured, std::vector<MediaDirectoryElement>& selected)
{
    std::cout << "\nCatalog profile: " << catalogProfileName(tier)
        << ". Type STANDARD (metadata), VERIFY (plus integrity), or ANALYZE (plus signal) to change it.\n"
        "Type GROUPS to configure optional raw tags, findings, integrity, and signal extraction.\n"
        "Type LIBRARIES to choose which configured collections to catalog (default: active libraries).\n"
        "Type JSON to toggle the optional JSON export (default: off).\n"
        "Type QUICK (default: reuse unchanged files) or DEEP (re-read every file) to choose the rescan mode.\n"
        "Enter keeps the current settings; BACK returns to the menu; EXIT quits.\n";
    for (;;) {
        std::string response;
        std::string current = MetadataSidecarFormatKey(archiveFormat);
        std::ranges::transform(current, current.begin(), [](unsigned char ch) {
            return static_cast<char>(std::toupper(ch));
        });
        const std::string prompt = "Archive original FLAC metadata [" + current +
            "] (NONE/BINARY/READABLE/BOTH): ";
        const auto choice = ReadManualSetting(prompt.c_str(), response);
        if (choice != MenuConfirmation::Run) {
            return choice;
        }
        if (response.empty()) {
            return MenuConfirmation::Run;
        }
        // JSON toggles the catalog JSON export, so the readable archive format is READABLE here.
        // YES and NO remain accepted from the earlier on/off prompt.
        const std::string formatKey = response == "YES" || response == "BINARY" ? "binary" :
            response == "NO" || response == "NONE" ? "none" : response == "READABLE" ? "json" :
            response == "BOTH" ? "both" : "";
        if (ParseMetadataSidecarFormat(formatKey, archiveFormat)) {
            return MenuConfirmation::Run;
        }
        if (response == "STANDARD" || response == "VERIFY" || response == "ANALYZE") {
            tier = response == "STANDARD" ? "catalog" : response == "VERIFY" ? "integrity" : "analysis";
            std::cout << "  Selected profile: " << catalogProfileName(tier) << '\n';
            continue;
        }
        if (response == "LIBRARIES") {
            const auto selection = ChooseCatalogLibraries(configured, selected);
            if (selection != MenuConfirmation::Run) return selection;
            continue;
        }
        if (response == "GROUPS") {
            for (;;) {
                CatalogExtractionSelection selection;
                std::string selectionError;
                if (!CatalogExtractionSelection::FromProfile(tier, groupOverrides, selection, selectionError)) {
                    std::cout << "Invalid extraction selection: " << selectionError << '\n';
                    break;
                }
                const auto groups = selection.GroupIds();
                const auto enabled = [&](std::string_view id) {
                    return std::ranges::find(groups, id) != groups.end();
                };
                std::cout << "  raw-tags: " << (enabled("G4") ? "ON" : "OFF")
                    << "; findings: " << (enabled("G6") ? "ON" : "OFF")
                    << "; integrity: " << (enabled("G7") ? "ON" : "OFF")
                    << "; signal: " << (enabled("G8") ? "ON" : "OFF") << '\n';
                std::string group;
                const auto groupChoice = ReadManualSetting(
                    "Toggle RAW-TAGS, FINDINGS, INTEGRITY, SIGNAL; DEFAULTS or DONE: ", group);
                if (groupChoice != MenuConfirmation::Run) return groupChoice;
                if (group.empty() || group == "DONE") break;
                if (group == "DEFAULTS") {
                    groupOverrides.clear();
                    continue;
                }
                std::string key;
                std::string groupId;
                if (group == "RAW-TAGS") { key = "rawTags"; groupId = "G4"; }
                else if (group == "FINDINGS") { key = "findings"; groupId = "G6"; }
                else if (group == "INTEGRITY") { key = "integrity"; groupId = "G7"; }
                else if (group == "SIGNAL") { key = "signal"; groupId = "G8"; }
                else {
                    std::cout << "Choose one listed optional group, DEFAULTS, or DONE.\n";
                    continue;
                }
                const bool newValue = !enabled(groupId);
                groupOverrides[key] = newValue;
                if (key == "signal" && newValue) groupOverrides["integrity"] = true;
                if (key == "integrity" && !newValue) groupOverrides["signal"] = false;
            }
            continue;
        }
        if (response == "QUICK" || response == "DEEP") {
            fullRescan = response == "DEEP";
            std::cout << "  Rescan mode: " << (fullRescan ? "deep (re-read every file)" : "quick (reuse unchanged files)")
                << '\n';
            continue;
        }
        if (response == "JSON") {
            exportJson = !exportJson;
            std::cout << "  JSON export: " << (exportJson ? "enabled" : "disabled") << '\n';
            continue;
        }
        std::cout << "Invalid selection. Enter NONE, BINARY, READABLE (JSON) or BOTH for the FLAC metadata archive, STANDARD, VERIFY or ANALYZE for the profile, QUICK or DEEP for the rescan mode, GROUPS, LIBRARIES or JSON.\n";
    }
}

void ShowConversionPreview(const FolderConversionPlan& plan)
{
    const bool sidecars = plan.options.sidecarFormat != MetadataSidecarFormat::None;
    std::cout << "\nOperation preview: "
        << (IsLossyTarget(plan.options.target) ? "FLAC to " + std::string(AudioTargetName(plan.options.target))
            : std::string("FLAC conversion")) << '\n'
        << "  Input: " << pathToUtf8(plan.input) << '\n'
        << "  Output: " << pathToUtf8(plan.output) << '\n'
        << "  Audio files: " << plan.audio.size()
        << (IsLossyTarget(plan.options.target) ? "; companions: " : "; files copied unchanged: ")
        << plan.companions.size()
        << "; metadata sidecars: " << (sidecars ? std::count_if(plan.audio.begin(), plan.audio.end(),
            [&](const PlannedFileConversion& file) {
                return FlacMetadata::AppliesTo(file.source, plan.options);
            }) : 0)
        << " (" << sidecarFormatName(plan.options.sidecarFormat) << ")\n"
        << "  Existing destinations: " << plan.existingTargets.size()
        << "; duplicate destinations: " << plan.collisions.size() << '\n'
        << "  Overwrite: " << (plan.overwrite ? "enabled" : "disabled") << '\n'
        << "  Parallel jobs: " << plan.workers
        << "; on file failure: " << (plan.continueOnError ? "record and continue" : "stop") << '\n';
    if (plan.update) {
        std::cout << "  Update: " << plan.upToDateAudio.size() << " audio and "
            << plan.upToDateCompanions.size() << " companion files up to date (kept); "
            << std::count_if(plan.audio.begin(), plan.audio.end(),
                [](const PlannedFileConversion& file) { return file.replace; }) +
               std::count_if(plan.companions.begin(), plan.companions.end(),
                [](const PlannedFileConversion& file) { return file.replace; })
            << " outdated destinations replaced\n";
        std::cout << "  Unverified outputs: " << plan.unverifiedOutputs.size()
            << " (profile mismatches: " << plan.profileMismatches.size()
            << "); orphan outputs reported, never deleted: " << plan.orphanOutputs.size() << '\n';
    }
    if (plan.options.target == AudioTarget::Flac) {
        std::cout << "  Source directories written: " << plan.directories.size()
            << "; unchanged folders skipped (audio, no conversions): " << plan.skippedDirectories.size() << '\n';
    }
    else {
        std::cout << "  Folders skipped (audio, no FLAC to convert): " << plan.skippedDirectories.size() << '\n';
    }
    for (const auto& skipped : plan.skippedDirectories) {
        spdlog::debug("Skipped unchanged folder: '{}' ({} files).",
            pathToUtf8(skipped.source), skipped.files);
    }
    if (plan.overwrite) {
        for (const auto& target : plan.existingTargets) {
            spdlog::debug("Existing destination selected for overwrite: '{}'.", pathToUtf8(target));
        }
    }
}

// One choice per tag-issue kind, applied to every affected file in all plans.
MenuConfirmation ResolveMenuTagIssues(std::vector<FolderConversionPlan>& plans)
{
    std::array<std::size_t, Mp3TagIssues::KindCount> counts{};
    for (const auto& plan : plans) {
        const auto planCounts = FolderConvert::CountTagIssues(plan);
        for (std::size_t index = 0; index < counts.size(); ++index) counts[index] += planCounts[index];
        for (const auto& file : plan.tagIssueFiles) {
            std::string kinds;
            for (const auto kind : Mp3TagIssues::AllKinds) {
                if (!file.found.Has(kind)) continue;
                if (!kinds.empty()) kinds += ", ";
                kinds += Mp3TagIssues::Name(kind);
            }
            spdlog::debug("Tag issues in '{}': {}.", pathToUtf8(file.source), kinds);
        }
    }
    if (std::all_of(counts.begin(), counts.end(), [](std::size_t count) { return count == 0; })) {
        return MenuConfirmation::Run;
    }
    const bool automatic = AppSettingsJson::AppSetting()->TagIssueResolution == "auto";
    Mp3TagIssues::Resolutions resolutions;
    std::cout << "\nTag issues found (the affected files are listed in the session log):\n";
    for (const auto kind : Mp3TagIssues::AllKinds) {
        const auto count = counts[static_cast<std::size_t>(kind)];
        if (count == 0) continue;
        const auto choices = Mp3TagIssues::Choices(kind);
        if (automatic) {
            resolutions.Set(kind, choices.front().action);
            std::cout << "  " << Mp3TagIssues::Name(kind) << " (" << count << " file(s)): "
                << choices.front().label << " [auto]\n";
            continue;
        }
        std::cout << "\n  " << Mp3TagIssues::Name(kind) << " (" << count << " file(s))\n"
            << "  " << Mp3TagIssues::Explanation(kind) << '\n';
        for (std::size_t index = 0; index < choices.size(); ++index) {
            std::cout << "    " << index + 1 << " - " << choices[index].label
                << (index == 0 ? " (recommended)" : "") << '\n';
        }
        const std::string prompt = "  Choose [1-" + std::to_string(choices.size()) + ", Enter = 1]: ";
        for (;;) {
            std::string response;
            const auto choice = ReadManualSetting(prompt.c_str(), response);
            if (choice != MenuConfirmation::Run) return choice;
            std::size_t selected = 1;
            if (!response.empty()) {
                selected = response.size() == 1 && response[0] >= '1' && response[0] <= '9'
                    ? static_cast<std::size_t>(response[0] - '0') : 0;
            }
            if (selected >= 1 && selected <= choices.size()) {
                resolutions.Set(kind, choices[selected - 1].action);
                break;
            }
            std::cout << "Invalid selection. Enter a listed number.\n";
        }
        if (resolutions.Get(kind) == Mp3TagIssues::Action::Stop) {
            std::cout << "Stopped for tag issues. No action was started.\n";
            return MenuConfirmation::Back;
        }
    }
    std::size_t skipped = 0;
    for (auto& plan : plans) {
        FolderConvert::ApplyTagIssueResolutions(plan, resolutions);
        skipped += plan.tagIssueSkipped.size();
    }
    if (skipped != 0) {
        std::cout << "  Files skipped by tag-issue choices: " << skipped
            << " (folders left without audio are omitted).\n";
    }
    return MenuConfirmation::Run;
}
}

// Persistent job for one executed menu conversion, replayable by "resume" and menu option 8 (F-014).
Jobs::JobBinding MenuConversionJob(const fs::path& source, const fs::path& target, const fs::path& outputRoot,
    const ConversionOptions& requested, const ConversionOptions& planned, bool overwrite)
{
    CommandLineOptions request;
    request.action = CommandAction::Convert;
    request.inputPath = pathToUtf8(source);
    request.overwrite = overwrite;
    request.outputName = pathToUtf8(target.filename());
    request.conversion = requested;
    request.conversion.job = {};
    request.conversion.targetSpecified = true;
    request.conversion.updateExisting = planned.updateExisting;
    request.conversion.tagIssues = planned.tagIssues;
    const auto settings = AppSettingsJson::AppSetting();
    request.noMetadataSidecar = requested.sidecarFormat == MetadataSidecarFormat::None && settings &&
        settings->MetadataSidecars.PolicyFor(requested.target) == MetadataSidecarPolicy::Optional;
    return ApplicationServices::NewJob(request, outputRoot);
}

Jobs::JobBinding MenuRepairJob(const AudioRepair::Plan& plan, const fs::path& outputRoot,
    const RepairIntegrity::Categories& categories, bool removeId3v1, bool overwrite)
{
    CommandLineOptions request;
    request.action = CommandAction::Repair;
    request.inputPath = pathToUtf8(plan.input);
    request.overwrite = overwrite;
    request.outputName = pathToUtf8(plan.output.filename());
    request.repairRemoveId3v1 = removeId3v1;
    request.recoverFlac = categories.recoverFlac;
    request.repairJobs = plan.workers;
    for (std::size_t i = 0; i < RepairCategoryOptions::Fields.size(); ++i) {
        request.repairCategories.modes[i] = categories.*RepairCategoryOptions::Fields[i].member;
    }
    return ApplicationServices::NewJob(request, outputRoot);
}

int ConvertConfiguredLibraries(const std::vector<MediaDirectoryElement>& mediaDirectoryList,
    const fs::path& outputRoot, ManualOperationSummary& summary, ConversionOptions options, bool overwrite)
{
    summary.unit = "audio files";
    if (mediaDirectoryList.empty()) {
        spdlog::error("No active media libraries configured for conversion.");
        return 1;
    }
    const bool lossy = IsLossyTarget(options.target);
    struct LibraryConversion {
        fs::path source;
        fs::path target;
        fs::path canonicalSource;
        fs::path canonicalTarget;
    };
    std::vector<LibraryConversion> conversions;
    for (const auto& mediaEntry : mediaDirectoryList) {
        const fs::path source = pathFromUtf8(mediaEntry.mediaPath);
        const fs::path name = pathFromUtf8(
            mediaEntry.mediaName && !mediaEntry.mediaName->empty()
                ? *mediaEntry.mediaName : directoryNameUtf8(source));
        if (name.empty() || name == "." || name == ".." || name.has_root_path() || name.has_parent_path()) {
            spdlog::error("Library name must be a single directory name: '{}'.", pathToUtf8(name));
            return 1;
        }
        std::error_code ec;
        const fs::path canonicalSource = fs::weakly_canonical(source, ec);
        if (ec || !fs::is_directory(canonicalSource, ec) || ec) {
            spdlog::error("Library path is not a readable directory: '{}'.", pathToUtf8(source));
            return 1;
        }
        const fs::path target = OutputLayout::Conversion(outputRoot, options.target, name);
        summary.outputs.push_back(absoluteDisplayPath(target));
        const fs::path canonicalTarget = fs::weakly_canonical(target, ec);
        if (ec) {
            spdlog::error("Cannot resolve conversion output directory: {}", ec.message());
            return 1;
        }
        // Convert via the configured paths; canonical (possibly UNC) paths are only for overlap checks.
        conversions.push_back({ source, target, canonicalSource, canonicalTarget });
    }
    for (std::size_t i = 0; i < conversions.size(); ++i) {
        for (std::size_t j = i + 1; j < conversions.size(); ++j) {
            if (isSameOrChildPath(conversions[i].canonicalSource, conversions[j].canonicalSource) ||
                isSameOrChildPath(conversions[j].canonicalSource, conversions[i].canonicalSource)) {
                spdlog::error("Selected conversion source libraries overlap: '{}' and '{}'. "
                    "Select non-overlapping roots; no conversion was started.",
                    pathToUtf8(conversions[i].source), pathToUtf8(conversions[j].source));
                return 1;
            }
        }
    }
    for (std::size_t i = 0; i < conversions.size(); ++i) {
        for (std::size_t j = 0; j < conversions.size(); ++j) {
            if (isSameOrChildPath(conversions[i].canonicalTarget, conversions[j].canonicalSource) ||
                isSameOrChildPath(conversions[j].canonicalSource, conversions[i].canonicalTarget) ||
                (i != j && isSameOrChildPath(conversions[i].canonicalTarget, conversions[j].canonicalTarget))) {
                spdlog::error("Conversion output overlaps a source library or another output: '{}'.",
                    pathToUtf8(conversions[i].target));
                return 1;
            }
        }
    }
    spdlog::info("Conversion target: {}; overwrite {}.", AudioTargetName(options.target),
        overwrite ? "enabled" : "disabled");
    std::vector<FolderConversionPlan> plans;
    const auto prepareAll = [&]() {
        plans.clear();
        for (const auto& conversion : conversions) {
            spdlog::info("Preparing conversion source folder: '{}'.", pathToUtf8(conversion.source));
            FolderConversionPlan plan;
            if (FolderConvert::PrepareConversion(conversion.source, conversion.target, overwrite, options, plan) != 0) {
                return false;
            }
            ShowConversionPreview(plan);
            if (!options.preset.empty()) std::cout << "  Preset: " << options.preset << '\n';
            std::cout << "  Conversion profile fingerprint: " << plan.profileFingerprint << '\n';
            plans.push_back(std::move(plan));
        }
        return true;
    };
    if (!prepareAll()) return 1;
    const bool offerUpdate = !overwrite && !options.updateExisting &&
        std::any_of(plans.begin(), plans.end(), [](const auto& plan) { return !plan.existingTargets.empty(); }) &&
        std::all_of(plans.begin(), plans.end(), [](const auto& plan) { return plan.collisions.empty(); });
    if (offerUpdate) {
        MenuConfirmation choice = MenuConfirmation::Run;
        if (ConfirmMenuUpdate(choice)) {
            options.updateExisting = true;
            if (!prepareAll()) return 1;
        } else if (choice != MenuConfirmation::Run) {
            return cancelledMenuResult(choice);
        }
    }
    if (options.updateExisting) {
        const auto choice = ResolveMenuUnverifiedOutputs(plans, options);
        if (choice != MenuConfirmation::Run) return cancelledMenuResult(choice);
        if (options.updateUnverifiedOutputPolicy != UpdateUnverifiedOutputPolicy::Unspecified &&
            !prepareAll()) return 1;
    }
    bool blocked = false;
    for (const auto& plan : plans) {
        blocked = FolderConvert::ReportDestinationConflicts(plan) || blocked;
    }
    if (blocked) {
        spdlog::error("No conversion was started; resolve the destination conflicts in all active libraries. "
            "Source files and existing outputs are unchanged.");
        return 1;
    }
    if (lossy) {
        const auto& profile = plans.front().options;
        if (options.target == AudioTarget::Mp3) {
            std::cout << "  Quality: LAME VBR " << profile.mp3Quality << "; "
                << (options.downmixToStereo ? "multichannel stereo downmix enabled" : "mono/stereo only")
                << "; configured MP3 sample-rate profile.\n";
        } else {
            std::cout << "  Quality: " << AudioTargetName(options.target) << " " << profile.bitrate << " kbit/s; "
                << (options.downmixToStereo ? "stereo downmix enabled" : "channel count retained")
                << "; configured sample-rate profile.\n";
        }
        std::cout << "  Source quality/channel properties are verified during conversion.\n";
    } else {
        const auto& profile = plans.front().options.ffmpeg.Flac;
        const auto rateHz = std::to_string(profile.SampleRateHz) + " Hz";
        const auto rate = profile.SampleRateMode == "keep" ? std::string("source sample rate")
            : profile.SampleRateMode == "cap" ? "source rate up to " + rateHz
            : profile.SampleRateMode == "family" ? "source rate family up to " + rateHz : rateHz;
        const auto depth = profile.BitDepthMode == "keep" ? std::string("source bit depth (16 or 24-bit)")
            : profile.BitDepthMode == "cap" ? "source bit depth up to " + std::to_string(profile.BitsPerSample) + "-bit"
            : std::to_string(profile.BitsPerSample) + "-bit";
        std::cout << "  Quality: " << depth << " / " << rate << ", " << profile.Resampler.DitherMethod
            << " dithering; "
            << (profile.Channels.Downmix == "stereo" ? "multichannel downmixed to stereo" : "channel count retained")
            << ".\n"
            << "  Tags and supported pictures mapped; original native FLAC metadata retained in sidecars\n"
            "  when enabled (otherwise any metadata the FLAC cannot carry stops the conversion).\n"
            "  Written folders keep every file; other audio (e.g. MP3) beside conversions is copied unchanged.\n"
            "  Folders with audio but nothing to convert are skipped and listed in conversion-audit.json.\n"
            "  Sources unchanged. Source quality is verified during conversion.\n";
    }
    if (lossy) {
        const auto tagChoice = ResolveMenuTagIssues(plans);
        if (tagChoice != MenuConfirmation::Run) {
            return cancelledMenuResult(tagChoice);
        }
    }
    const auto confirmation = ConfirmPreview();
    if (confirmation != MenuConfirmation::Run) {
        return cancelledMenuResult(confirmation);
    }
    summary.Start();
    std::size_t totalFiles = 0;
    std::size_t resumedFiles = 0;
    for (const auto& plan : plans) {
        totalFiles += plan.audio.size() + plan.companions.size() + plan.resumedInstalled;
        resumedFiles += plan.resumedInstalled;
    }
    RunLogging::PhaseProgress overallProgress("Conversion overall", totalFiles,
        "files", "", "conversion.execution");
    overallProgress.AddResumed(resumedFiles);
    bool partial = false;
    for (std::size_t index = 0; index < plans.size(); ++index) {
        spdlog::info("Conversion source folder: '{}'.", pathToUtf8(plans[index].input));
        plans[index].options.job = MenuConversionJob(conversions[index].source, conversions[index].target,
            outputRoot, options, plans[index].options, overwrite);
        const int result = FolderConvert::ExecuteConversion(plans[index], &summary.conversion, &overallProgress);
        if (!summary.conversion.actualOutput.empty())
            summary.outputs[index] = summary.conversion.actualOutput;
        if (result == FolderConvert::PausedResult) {
            summary.pausedJob = plans[index].options.job.id;
            for (std::size_t rest = index + 1; rest < plans.size(); ++rest) summary.notStarted.push_back(plans[rest].input);
            overallProgress.Finish(false);
            return 0;
        }
        // ContinueOnError: a library completed with recorded failures (1) does not stop the others.
        if (result > 0 && plans[index].continueOnError) {
            partial = true;
            continue;
        }
        if (result != 0) {
            overallProgress.Finish(false);
            return 1;
        }
    }
    overallProgress.Finish(!partial);
    return partial ? 1 : 0;
}

int ConvertFLACToFLAC(const std::vector<MediaDirectoryElement>& libraries, const fs::path& outputRoot,
    ManualOperationSummary& summary)
{
    ConversionOptions options{};
    const auto settingsChoice = ConfigureMenuSidecars(options);
    if (settingsChoice != MenuConfirmation::Run) {
        return cancelledMenuResult(settingsChoice);
    }
    return ConvertConfiguredLibraries(libraries, outputRoot, summary, options, false);
}

int ConvertFLACToMP3(const std::vector<MediaDirectoryElement>& libraries, const fs::path& outputRoot,
    ManualOperationSummary& summary)
{
    ConversionOptions options{ AudioTarget::Mp3, 0, false };
    bool overwrite = false;
    auto settingsChoice = ConfigureManualMp3(options, overwrite);
    if (settingsChoice == MenuConfirmation::Run) {
        settingsChoice = ConfigureMenuSidecars(options);
    }
    if (settingsChoice != MenuConfirmation::Run) {
        return cancelledMenuResult(settingsChoice);
    }
    return ConvertConfiguredLibraries(libraries, outputRoot, summary, options, overwrite);
}

MenuConfirmation ConfigureMenuConversion(ConversionOptions& options, bool& overwrite)
{
    std::cout << "\nChoose an output target: 1 FLAC, 2 MP3, 3 Opus, 4 AAC [1].\n"
        "Enter keeps FLAC; PRESET chooses an existing conversion preset; BACK returns to the menu; EXIT quits.\n";
    for (;;) {
        std::string response;
        const auto choice = ReadManualSetting("Target [1-4]: ", response);
        if (choice != MenuConfirmation::Run) return choice;
        if (response == "PRESET") {
            const auto& presets = AppSettingsJson::AppSetting()->Presets;
            for (std::size_t index = 0; index < presets.size(); ++index) {
                std::cout << "  " << index + 1 << " - " << presets[index].Name
                    << " (" << AudioTargetName(presets[index].Target) << ")\n";
            }
            const auto presetChoice = ReadManualSetting("Preset number (Enter returns to targets): ", response);
            if (presetChoice != MenuConfirmation::Run) return presetChoice;
            if (response.empty()) continue;
            std::size_t index = 0;
            const auto end = response.data() + response.size();
            const auto parsed = std::from_chars(response.data(), end, index);
            if (parsed.ec != std::errc{} || parsed.ptr != end || !index || index > presets.size()) {
                std::cout << "Invalid preset number.\n";
                continue;
            }
            const auto& preset = presets[index - 1];
            options.targetSpecified = false;
            std::string error;
            if (!ApplyConversionPreset(preset, options, error)) {
                spdlog::error("Cannot apply conversion preset: {}", error);
                return MenuConfirmation::Error;
            }
            options.preset = preset.Name;
            break;
        }
        if (response.empty() || response == "1" || response == "FLAC") {
            options.target = AudioTarget::Flac;
            break;
        }
        if (response == "2" || response == "MP3") {
            options.target = AudioTarget::Mp3;
            break;
        }
        if (response == "3" || response == "OPUS") {
            options.target = AudioTarget::Opus;
            break;
        }
        if (response == "4" || response == "AAC") {
            options.target = AudioTarget::Aac;
            break;
        }
        std::cout << "Invalid target. Choose FLAC, MP3, Opus or AAC.\n";
    }

    if (options.target == AudioTarget::Mp3) {
        const auto choice = ConfigureManualMp3(options, overwrite);
        if (choice != MenuConfirmation::Run) return choice;
        return ConfigureMenuSidecars(options);
    }

    const auto readBoolean = [](const char* prompt, bool& value) {
        for (;;) {
            std::string response;
            const auto choice = ReadManualSetting(prompt, response);
            if (choice != MenuConfirmation::Run) return choice;
            if (response.empty()) return MenuConfirmation::Run;
            if (response == "NO") {
                value = false;
                return MenuConfirmation::Run;
            }
            if (response == "YES") {
                value = true;
                return MenuConfirmation::Run;
            }
            std::cout << "Invalid selection. Enter YES or NO.\n";
        }
    };

    if (IsLossyTarget(options.target)) {
        const auto downmix = readBoolean(options.downmixToStereo
            ? "Allow multichannel audio to be downmixed to stereo [YES] (YES/NO): "
            : "Allow multichannel audio to be downmixed to stereo [NO] (YES/NO): ",
            options.downmixToStereo);
        if (downmix != MenuConfirmation::Run) return downmix;
    }
    const auto replace = readBoolean(
        "Overwrite existing output, metadata sidecars and companions [NO] (YES/NO): ", overwrite);
    if (replace != MenuConfirmation::Run) return replace;
    return ConfigureMenuSidecars(options);
}

int ConvertLibraryMenu(const std::vector<MediaDirectoryElement>& libraries, const fs::path& outputRoot,
    ManualOperationSummary& summary)
{
    ConversionOptions options{};
    bool overwrite = false;
    const auto choice = ConfigureMenuConversion(options, overwrite);
    if (choice != MenuConfirmation::Run) return cancelledMenuResult(choice);
    return ConvertConfiguredLibraries(libraries, outputRoot, summary, options, overwrite);
}

void PrintRepairFindingCounts(const AudioRepair::Plan& plan)
{
    struct Counts { std::size_t repairable{}, review{}, information{}; };
    std::map<std::string, Counts> rules;
    for (const auto& finding : plan.findings) {
        auto& counts = rules[finding.rule];
        if (finding.status == "repairable") ++counts.repairable;
        else if (finding.status == "informational") ++counts.information;
        else ++counts.review;
    }
    for (const auto& [rule, counts] : rules) {
        std::cout << "    " << rule << ": " << counts.repairable << " repairable finding(s), "
            << counts.review << " finding(s) for review";
        if (counts.information) std::cout << ", " << counts.information << " informational finding(s)";
        std::cout << '\n';
    }
}

MenuConfirmation ConfigureRepairCategories(RepairIntegrity::Categories& categories)
{
    for (const auto& field : RepairCategoryOptions::Fields) {
        const auto prompt = std::string("  ") + field.key + " [" +
            std::string(RepairIntegrity::ModeName(categories.*field.member)) + "] (" + field.Choices() + "): ";
        for (;;) {
            std::string response;
            const auto choice = ReadManualSetting(prompt.c_str(), response);
            if (choice != MenuConfirmation::Run) return choice;
            if (response.empty()) break;
            std::ranges::transform(response, response.begin(),
                [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
            RepairIntegrity::Mode mode;
            if (field.Parse(response, mode)) {
                categories.*field.member = mode;
                break;
            }
            std::cout << "Invalid " << field.key << " mode. Choose " << field.Choices() << ".\n";
        }
    }
    return MenuConfirmation::Run;
}

int RepairConfiguredLibraries(const std::vector<MediaDirectoryElement>& libraries,
    const fs::path& outputRoot, RepairIntegrity::Categories categories, ManualOperationSummary& summary)
{
    summary.unit = "audio files repaired";
    std::vector<MediaDirectoryElement> selected;
    std::vector<MediaDirectoryElement> protectedLibraries;
    for (const auto& library : libraries) {
        if (library.isActive) selected.push_back(library);
        if (!library.mediaPath.empty()) {
            protectedLibraries.push_back(library);
            protectedLibraries.back().isActive = true;
        }
    }
    if (selected.empty()) {
        spdlog::error("No active media libraries configured for repair.");
        return 1;
    }

    std::map<std::string, fs::path> subtrees;
    bool inspectOnly = true;
    for (;;) {
        std::string response;
        const auto choice = ReadManualSetting(
            "Choose mode: Inspect only [1] or Create repaired copies [2] (default: 1), LIBRARIES or SUBTREE: ", response);
        if (choice != MenuConfirmation::Run) return cancelledMenuResult(choice);
        if (response == "LIBRARIES") {
            const auto selection = ChooseCatalogLibraries(libraries, selected);
            if (selection != MenuConfirmation::Run) return cancelledMenuResult(selection);
            continue;
        }
        if (response == "SUBTREE") {
            if (selected.size() != 1) {
                std::cout << "Select one library with LIBRARIES before setting its subtree.\n";
                continue;
            }
            const auto scope = ReadManualSetting("Relative folder (Enter clears the subtree): ", response, false);
            if (scope != MenuConfirmation::Run) return cancelledMenuResult(scope);
            const auto& library = selected.front();
            if (response.empty()) {
                subtrees.erase(library.mediaPath);
                continue;
            }
            const auto relative = pathFromUtf8(response);
            if (relative.has_root_path() || std::ranges::any_of(relative, [](const auto& part) {
                    return part == "." || part == "..";
                })) {
                std::cout << "Choose a relative folder without traversal components.\n";
                continue;
            }
            subtrees[library.mediaPath] = relative;
            std::cout << "  Selected subtree: " << pathToUtf8(relative) << '\n';
            continue;
        }
        if (response.empty() || response == "1") break;
        if (response == "2") {
            inspectOnly = false;
            break;
        }
        std::cout << "Invalid selection. Enter 1, 2, LIBRARIES or SUBTREE.\n";
    }

    bool overwrite = false;
    auto integrityBeforeRecovery = categories.integrity;
    for (; !inspectOnly;) {
        std::string response;
        const auto choice = ReadManualSetting(
            "Overwrite existing repair output [NO] (YES/NO), CATEGORIES to change checks, or RECOVERY for FLAC recovery: ",
            response);
        if (choice != MenuConfirmation::Run) return cancelledMenuResult(choice);
        if (response == "CATEGORIES") {
            const auto selection = ConfigureRepairCategories(categories);
            if (selection != MenuConfirmation::Run) return cancelledMenuResult(selection);
            if (categories.integrity == RepairIntegrity::Mode::Off) categories.recoverFlac = false;
            std::cout << "  " << RepairCategoryOptions::Summary(categories) << '\n';
            continue;
        }
        if (response == "RECOVERY") {
            categories.recoverFlac = !categories.recoverFlac;
            if (categories.recoverFlac) {
                integrityBeforeRecovery = categories.integrity;
                categories.integrity = RepairIntegrity::Mode::Fix;
            } else if (categories.integrity == RepairIntegrity::Mode::Fix) {
                categories.integrity = integrityBeforeRecovery;
            }
            std::cout << "  " << RepairCategoryOptions::Summary(categories) << '\n';
            continue;
        }
        if (response.empty() || response == "NO") break;
        if (response == "YES") {
            overwrite = true;
            break;
        }
        std::cout << "Invalid selection. Enter YES, NO, CATEGORIES or RECOVERY.\n";
    }
    bool removeId3v1 = false;
    if (!inspectOnly && categories.metadata != RepairIntegrity::Mode::Fix) {
        std::cout << "  ID3v1 removal is unavailable unless metadata is in fix mode. Keep NO.\n";
    }
    for (; !inspectOnly;) {
        std::string response;
        const auto choice = ReadManualSetting("Remove redundant MP3 ID3v1 tags [NO] (YES/NO): ", response);
        if (choice != MenuConfirmation::Run) return cancelledMenuResult(choice);
        if (response.empty() || response == "NO") break;
        if (response == "YES") {
            removeId3v1 = true;
            break;
        }
        std::cout << "Invalid selection. Enter YES or NO.\n";
    }
    if (inspectOnly) {
        for (auto* mode : { &categories.metadata, &categories.integrity }) {
            if (*mode == RepairIntegrity::Mode::Fix) *mode = RepairIntegrity::Mode::Detect;
        }
    }
    const auto rules = RepairIntegrity::EffectiveRules(categories, {}, removeId3v1);
    summary.outputDescription = RepairCategoryOptions::Summary(categories);

    std::vector<AudioRepair::Plan> plans;
    plans.reserve(libraries.size());
    for (const auto& library : selected) {
        const fs::path libraryRoot = pathFromUtf8(library.mediaPath);
        const auto subtree = subtrees.find(library.mediaPath);
        auto source = libraryRoot;
        if (subtree != subtrees.end()) {
            for (const auto& part : subtree->second) {
                source /= part;
                std::error_code ec;
                if (!fs::is_directory(source, ec) || ec || PlatformUtils::IsLinkOrReparsePoint(source)) {
                    spdlog::error("Repair subtree is unavailable or uses a link: '{}'.", pathToUtf8(source));
                    return 1;
                }
            }
            if (!isSameOrChildPath(fs::canonical(source), fs::canonical(libraryRoot))) {
                spdlog::error("Repair subtree resolves outside the configured library.");
                return 1;
            }
        }
        const auto sourceKey = fs::canonical(source);
        if (std::ranges::any_of(plans, [&](const auto& previous) {
            const auto previousKey = fs::canonical(previous.input);
            return isSameOrChildPath(sourceKey, previousKey) || isSameOrChildPath(previousKey, sourceKey);
        })) {
            spdlog::error("Selected repair input scopes overlap: '{}'.", pathToUtf8(source));
            return 1;
        }
        const fs::path name = pathFromUtf8(library.mediaName && !library.mediaName->empty()
            ? *library.mediaName : directoryNameUtf8(libraryRoot));
        if (name.empty() || name == "." || name == ".." || name.has_root_path() || name.has_parent_path()) {
            spdlog::error("Library name must be a single directory name: '{}'.", pathToUtf8(name));
            return 1;
        }
        AudioRepair::Plan plan;
        auto target = OutputLayout::Repair(outputRoot, name);
        if (subtree != subtrees.end()) target /= subtree->second;
        if (!ApplicationServiceOperations::ValidateRepairOutput(target, protectedLibraries)) return 1;
        if (AudioRepair::Prepare(source, target, overwrite, rules, plan, plan.workers, inspectOnly, categories) != 0) return 1;
        if (!inspectOnly) summary.outputs.push_back(absoluteDisplayPath(target));
        std::cout << (inspectOnly ? "\nInspect FLAC/MP3 (no repaired copies)\n"
                                  : "\nOperation preview: validate and repair FLAC/MP3\n")
            << "  " << RepairCategoryOptions::Summary(categories) << '\n'
            << "  Input: " << pathToUtf8(plan.input) << '\n';
        if (inspectOnly) {
            std::cout << "  FLAC/MP3 files inspected: " << plan.inspectedFiles << '\n';
            PrintRepairFindingCounts(plan);
            plans.push_back(std::move(plan));
            continue;
        }
        std::cout
            << "  Output: " << pathToUtf8(plan.output) << '\n'
            << "  FLAC/MP3 files inspected: " << plan.inspectedFiles << '\n'
            << "  Files to repair: " << std::count_if(plan.files.begin(), plan.files.end(),
                [](const AudioRepair::PlannedFile& file) { return file.repair; }) << '\n'
            << "  Files copied unchanged in affected folders: " << std::count_if(plan.files.begin(), plan.files.end(),
                [](const AudioRepair::PlannedFile& file) { return !file.repair; }) << '\n'
            << "  Affected folders: " << plan.repairedFolders.size()
            << "; unresolved findings: " << std::count_if(plan.findings.begin(), plan.findings.end(),
                [](const AudioRepair::Finding& finding) {
                    return finding.status == "manual-review" || finding.status == "unreadable";
                }) << '\n'
            << "  Overwrite: " << (overwrite ? "enabled" : "disabled") << '\n'
            << "  Remove redundant MP3 ID3v1: " << (removeId3v1 ? "enabled" : "disabled") << '\n'
            << "  Parallel workers: " << plan.workers << '\n'
            << "  Existing destination conflicts: " << plan.conflicts.size() << '\n';
        PrintRepairFindingCounts(plan);
        AudioRepair::ReportDestinationConflicts(plan);
        plans.push_back(std::move(plan));
    }

    if (inspectOnly) {
        summary.Start();
        if (!AudioRepair::WritePreviewReports(plans)) return 1;
        summary.unit = "audio files inspected";
        for (const auto& plan : plans) summary.completed += plan.inspectedFiles;
        return 0;
    }

    for (std::size_t i = 0; i < plans.size(); ++i) {
        for (std::size_t j = 0; j < plans.size(); ++j) {
            if (i == j) continue;
            std::error_code leftError, otherTargetError;
            const auto target = fs::weakly_canonical(plans[i].output, leftError);
            const auto otherTarget = fs::weakly_canonical(plans[j].output, otherTargetError);
            if (otherTargetError ||
                isSameOrChildPath(target, otherTarget) || isSameOrChildPath(otherTarget, target)) {
                spdlog::error("Repair output collides with another library's repair output: '{}'.",
                    pathToUtf8(plans[i].output));
                return 1;
            }
        }
    }
    if (!AudioRepair::WritePreviewReports(plans)) return 1;

    if (std::any_of(plans.begin(), plans.end(),
            [](const AudioRepair::Plan& plan) { return !plan.conflicts.empty(); })) {
        spdlog::error("Repair destination conflicts; no repair was started.");
        return 1;
    }

    std::cout << "  Sources are unchanged. Only folders with safe repairs are copied; other files in those folders "
        "are copied byte-for-byte.\n"
        "  Detect modes only report findings. Container and full-decode checks never make edits.\n"
        "  Integrity edits require proof of unchanged PCM even with full decode off.\n"
        "  MP3 ID3v1 tags are kept unless removal was explicitly enabled.\n"
        "  repair-report.json records findings, applied rules and installed files.\n";
    const auto confirmation = ConfirmPreview();
    if (confirmation != MenuConfirmation::Run) return cancelledMenuResult(confirmation);

    summary.Start();
    bool needsReview = false;
    for (std::size_t index = 0; index < plans.size(); ++index) {
        std::size_t repaired = 0, copied = 0;
        plans[index].job = MenuRepairJob(plans[index], outputRoot, categories, removeId3v1, overwrite);
        const int result = AudioRepair::Execute(plans[index], &repaired, &copied);
        summary.completed += repaired;
        summary.conversion.copied += copied;
        if (result == AudioRepair::PausedResult) {
            summary.pausedJob = plans[index].job.id;
            for (std::size_t rest = index + 1; rest < plans.size(); ++rest) summary.notStarted.push_back(plans[rest].input);
            return 0;
        }
        if (result < 0) return 1;
        needsReview = needsReview || result > 0;
    }
    return needsReview ? 1 : 0;
}

std::vector<Jobs::JobRecord> unfinishedJobs()
{
    std::vector<Jobs::JobRecord> records;
    for (auto& record : Jobs::ListRecords()) {
        if (record.status != "stale") records.push_back(std::move(record));
    }
    return records;
}

// Shown at menu start: paused runs and runs that stopped abnormally (crash, kill, power loss).
void ShowUnfinishedWorkBanner()
{
    const auto records = unfinishedJobs();
    if (records.empty()) return;
    std::cout << "\nUnfinished work found (" << records.size() << "):\n";
    for (const auto& record : records) {
        const char* what = record.status == "paused" ? "paused"
            : record.status == "interrupted" ? "stopped abnormally"
            : record.status == "running" ? "running in another process"
            : record.status == "failed-items" ? "finished with failed files" : "stopped after an error";
        std::cout << "  " << record.id << ": " << record.operation << ' ' << what << ", "
                  << record.completed << '/' << record.total << " done\n    Output: " << record.output << '\n';
        if (!record.lastItem.empty()) std::cout << "    Last item: " << record.lastItem << '\n';
    }
    std::cout << "Choose More tools > Unfinished work to resume without losing completed files.\n";
}

int ManageUnfinishedWork()
{
    const auto records = Jobs::ListRecords();
    if (records.empty()) {
        std::cout << "No unfinished work.\n";
        return ReturnToMenu;
    }
    std::cout << '\n';
    for (std::size_t index = 0; index < records.size(); ++index) {
        std::cout << "  " << index + 1 << " - " << ApplicationServices::DescribeJob(records[index])
                  << "\n    Next: " << ApplicationServices::NextJobStep(records[index]) << '\n';
    }
    std::size_t selected = 0;
    for (;;) {
        std::string response;
        const auto choice = ReadManualSetting("Enter a job number, BACK for the menu or EXIT to quit: ", response);
        if (choice != MenuConfirmation::Run) return cancelledMenuResult(choice);
        if (!response.empty() && std::all_of(response.begin(), response.end(),
                [](unsigned char c) { return std::isdigit(c) != 0; }) && response.size() < 4) {
            selected = static_cast<std::size_t>(std::stoul(response));
            if (selected >= 1 && selected <= records.size()) break;
        }
        std::cout << "Invalid selection. Enter a listed job number.\n";
    }
    const auto& record = records[selected - 1];
    if (record.status == "running") {
        std::cout << "Job " << record.id << " is running in process " << record.pid << "; wait for it to finish.\n";
        return ReturnToMenu;
    }
    const bool resumable = record.status != "stale" && record.status != "failed-items";
    std::string prompt = "Action: ";
    if (resumable) {
        prompt += "RESUME";
        if (!record.suspects.empty()) prompt += ", SKIP (resume, setting aside files that stopped earlier runs)";
        prompt += ", ";
    }
    if (record.status == "failed-items") prompt += "RETRY (failed files only), ";
    prompt += "DISMISS (forget; output unchanged), BACK: ";
    for (;;) {
        std::string response;
        const auto choice = ReadManualSetting(prompt.c_str(), response);
        if (choice != MenuConfirmation::Run) return cancelledMenuResult(choice);
        CommandLineOptions request;
        request.jobId = record.id;
        if (resumable && (response == "RESUME" || (response == "SKIP" && !record.suspects.empty()))) {
            request.action = CommandAction::Resume;
            request.skipSuspect = response == "SKIP";
            request.interactiveCatalogResume = record.operation == "catalog";
        }
        else if (response == "RETRY" && record.status == "failed-items") {
            request.action = CommandAction::Jobs;
            request.jobsCommand = "retry";
        }
        else if (response == "DISMISS") {
            request.action = CommandAction::Jobs;
            request.jobsCommand = "dismiss";
        }
        else {
            std::cout << "Invalid selection.\n";
            continue;
        }
        const int result = ApplicationServices::Run(request);
        if (result == 3) std::cout << "Paused again; return to Unfinished work later to continue.\n";
        return result == 3 ? 0 : result;
    }
}

// ScanFolderAndCreateJSON result when a scan job paused at a batch boundary (nothing was published).
constexpr int ScanPausedResult = 2;
using ScanJobFactory = std::function<Jobs::JobBinding(const MediaDirectoryElement&)>;

struct CatalogScanPublication
{
    fs::path reportRoot;
    fs::path scopedExport;
    SourceFolderScope::Folders excludedFolders;
    bool exportJson{false};
    // Error policy: with continueOnError, unreadable tracks are left out of the commit and recorded as
    // catalog failures; maxErrors > 0 stops the run (pausing an active job) once that many tracks failed.
    bool continueOnError{false};
    std::size_t maxErrors{0};
    std::function<bool(const DirectoryContentEntryList&, const std::vector<CatalogFileFailure>&)> commit;
    std::function<bool(const DirectoryContentEntryList&, const fs::path&, ScanReport&)> exportArchives;
    std::function<bool()> canceled;
};

struct PreparedCatalogDiscovery
{
    std::vector<MediaAlbumListPtr> batches;
    ScanDiscoveryCounts counts;
};

void logCatalogPartial(std::size_t failedTracks)
{
    if (failedTracks > 0) {
        spdlog::error("SQLite catalog committed with errors: {} track(s) could not be read.", failedTracks);
    }
    else {
        spdlog::error("SQLite catalog committed, but one or more optional outputs failed.");
    }
}

int ScanFolderAndCreateJSON(std::vector<MediaDirectoryElement> mediaDirectoryList, bool bIncludeMetadata,
    const fs::path& outputRoot, MetadataSidecarFormat archiveFormat, bool preview = false,
    ManualOperationSummary* summary = nullptr, bool fullRescan = false, const ScanJobFactory& jobFor = {},
    std::vector<DirectoryContentEntryList>* capturedAlbums = nullptr,
    const CatalogScanPublication* publication = nullptr,
    PreparedCatalogDiscovery* catalogDiscovery = nullptr)
{
    if (capturedAlbums != nullptr && capturedAlbums->size() != mediaDirectoryList.size()) {
        spdlog::error("Catalog extraction output does not match the selected library count.");
        return 1;
    }
    if (summary) {
        summary->unit = "JSON batch files";
    }
    const auto reportPreflight = [&](const fs::path& source, const fs::path& target,
        const std::string& message, const fs::path& affected, const std::error_code& error = {}) {
        ScanReport report;
        report.runId = std::to_string(std::chrono::system_clock::now().time_since_epoch().count());
        report.status = "failed";
        report.scanTier = AppSettingsJson::AppSetting()->ScanTier;
        report.sourceRoot = pathToUtf8(source.empty() ? fs::path(".") : source);
        report.outputDirectory = pathToUtf8(target.empty() ? fs::path(".") : target);
        if (publication) report.sqliteCommitted = false;
        report.diagnostics.push_back({
            std::nullopt, std::nullopt,
            { "preflight", "filesystem", DiagnosticCode::ScanPreflightFailed,
                DiagnosticSeverity::Error, message },
            affected.empty() ? std::nullopt : std::optional<std::string>(pathToUtf8(affected)),
            error ? std::optional<int>(error.value()) : std::nullopt,
            error ? std::optional<std::string>(error.category().name()) : std::nullopt
        });
        writeFallbackScanReport(report, mediaDirectoryList);
    };
    std::vector<std::vector<MediaAlbumListPtr>> preparedAlbums;
    std::vector<ScanDiscoveryCounts> preparedDiscovery;
    if (preview) {
        if (mediaDirectoryList.empty()) {
            spdlog::error("No active media libraries configured for scanning.");
            return 1;
        }
        std::vector<fs::path> targets;
        for (auto& library : mediaDirectoryList) {
            const auto source = absoluteDisplayPath(pathFromUtf8(library.mediaPath));
            spdlog::info("Preparing scan source folder: '{}'.", pathToUtf8(source));
            if (!library.mediaName || library.mediaName->empty()) {
                library.mediaName = directoryNameUtf8(source);
            }
            const auto name = pathFromUtf8(*library.mediaName);
            if (name.empty() || name == "." || name == ".." || name.has_root_path() || name.has_parent_path()) {
                spdlog::error("Library name must be a single directory name: '{}'.", *library.mediaName);
                reportPreflight(source, outputRoot, "Library name must be a single directory name.", name);
                return 1;
            }
            const auto target = absoluteDisplayPath(OutputLayout::Catalog(outputRoot, name));
            if (summary) {
                summary->outputs.push_back(target);
            }
            std::error_code ec;
            const auto key = fs::weakly_canonical(target, ec);
            if (ec) {
                spdlog::error("Cannot resolve scan destination: {}", ec.message());
                reportPreflight(source, target, "Cannot resolve scan destination: " + ec.message(), target, ec);
                return 1;
            }
            for (const auto& other : mediaDirectoryList) {
                const auto sourceKey = fs::weakly_canonical(pathFromUtf8(other.mediaPath), ec);
                if (ec || isSameOrChildPath(key, sourceKey) || isSameOrChildPath(sourceKey, key)) {
                    spdlog::error("Scan destination overlaps an active source library: '{}'.", pathToUtf8(target));
                    reportPreflight(source, target, "Scan destination overlaps an active source library.", target, ec);
                    return 1;
                }
            }
            if (std::any_of(targets.begin(), targets.end(), [&](const fs::path& other) {
                    return isSameOrChildPath(key, other) || isSameOrChildPath(other, key);
                })) {
                spdlog::error("Scan library output collision: '{}'.", pathToUtf8(target));
                reportPreflight(source, target, "Scan library output collision.", target);
                return 1;
            }
            targets.push_back(key);
            std::size_t previous = 0;
            const auto targetIo = scanOutputIoPath(target);
            const bool targetExists = fs::exists(targetIo, ec);
            if (ec || (targetExists && !fs::is_directory(targetIo, ec)) || ec) {
                spdlog::error("Cannot inspect scan destination: '{}'.", pathToUtf8(target));
                reportPreflight(source, target, "Cannot inspect scan destination.", target, ec);
                return 1;
            }
            if (targetExists) {
                for (fs::directory_iterator it(targetIo, ec), end; !ec && it != end; it.increment(ec)) {
                    if (isGeneratedJsonOutput(*it, ec)) {
                        ++previous;
                    }
                }
                if (ec) {
                    spdlog::error("Cannot inspect existing JSON: {}", ec.message());
                    reportPreflight(source, target, "Cannot inspect existing JSON: " + ec.message(),
                        target, ec);
                    return 1;
                }
            }
            std::vector<MediaAlbumListPtr> batches;
            std::size_t albumCount = 0;
            std::size_t tracks = 0;
            ScanDiscoveryCounts discovered;
            AlbumCollection collection;
            try {
                for (auto albums : collection.LoadAlbumsCo(
                    source, false, AppSettingsJson::AppSetting()->AlbumsSplitThreshold, &discovered)) {
                    albumCount += albums->size();
                    for (const auto& album : *albums) {
                        tracks += album.trackList.size();
                    }
                    batches.push_back(albums);
                }
            }
            catch (const fs::filesystem_error& error) {
                spdlog::error("Scan preview discovery failed: {}", error.what());
                reportPreflight(source, target, error.what(), error.path1(), error.code());
                return 1;
            }
            std::cout << "\nOperation preview: scan to JSON\n"
                << "  Input: " << pathToUtf8(source) << '\n'
                << "  Output: " << pathToUtf8(target) << '\n'
                << "  Diagnostics: " << pathToUtf8(target / "scan-report.json") << '\n'
                << "  Albums: " << albumCount << "; tracks: " << tracks
                << "; metadata batches: " << batches.size() << '\n'
                << "  Folders beyond RecursionDirectorySearchDepth: "
                << discovered.skippedDepthFolders.size() << '\n'
                << "  JSON output count is determined during serialization.\n"
                << "  Existing generated JSON files to replace: " << previous << '\n'
                << "  Byte-exact FLAC metadata archives: "
                << MetadataSidecarFormatKey(archiveFormat) << '\n'
                << "  Previous manifest-owned archives will be "
                << (archiveFormat != MetadataSidecarFormat::None ? "replaced or retired" : "removed")
                << " after a successful scan.\n"
                << "  Overwrite: generated JSON and manifest; databases and sources unchanged.\n";
            const auto showExtensions = [](const char* label, const auto& counts) {
                if (counts.empty()) return;
                std::cout << "  " << label << ":";
                for (const auto& [extension, count] : counts) {
                    std::cout << ' ' << (extension.empty() ? "(none)" : extension) << '=' << count;
                }
                std::cout << '\n';
            };
            showExtensions("Accepted audio by extension", discovered.audioByExtension);
            showExtensions("Skipped files by extension", discovered.skippedByExtension);
            if (batches.empty()) {
                spdlog::error("No albums found; no output will be replaced.");
                reportPreflight(source, target, "No albums found; no output will be replaced.", source);
                return 1;
            }
            preparedAlbums.push_back(std::move(batches));
            preparedDiscovery.push_back(std::move(discovered));
        }
        const auto confirmation = ConfirmPreview();
        if (confirmation != MenuConfirmation::Run) {
            return cancelledMenuResult(confirmation);
        }
        if (summary) {
            summary->Start();
        }
    }
    spdlog::info("Byte-exact FLAC metadata archive export: {}.",
        (archiveFormat != MetadataSidecarFormat::None || (publication && publication->exportArchives)) ? "enabled" : "disabled");
    std::size_t libraryIndex = 0;
    for (auto& mediaEntry : mediaDirectoryList)
    {
        auto startTime = std::chrono::steady_clock::now();
        const fs::path libraryPath = pathFromUtf8(mediaEntry.mediaPath);
        spdlog::info("Scan source folder: '{}'.", pathToUtf8(libraryPath));
        if (!mediaEntry.mediaName.has_value() || mediaEntry.mediaName->empty()) {
            mediaEntry.mediaName = directoryNameUtf8(libraryPath);
        }
        const fs::path libraryName = pathFromUtf8(mediaEntry.mediaName.value());
        const auto preflightFailure = [&](const std::string& message, const fs::path& affected,
            const std::error_code& error = {}) {
            reportPreflight(libraryPath, OutputLayout::Catalog(outputRoot, libraryName), message, affected, error);
        };
        if (libraryName.empty() || libraryName == "." || libraryName == ".." ||
            libraryName.has_root_path() || libraryName.has_parent_path()) {
            spdlog::error("Library name must be a single directory name: '{}'.", mediaEntry.mediaName.value());
            preflightFailure("Library name must be a single directory name.", libraryName);
            return 1;
        }
        std::error_code ec;
        const fs::path targetDirectory = fs::absolute(
            publication && !publication->scopedExport.empty()
                ? publication->scopedExport : OutputLayout::Catalog(outputRoot, libraryName), ec);
        if (ec) {
            spdlog::error("Cannot resolve scan output directory: {}", ec.message());
            preflightFailure("Cannot resolve scan output directory: " + ec.message(), outputRoot, ec);
            return 1;
        }
        const fs::path libraryIoPath = fs::absolute(libraryPath, ec);
        if (ec) {
            spdlog::error("Cannot resolve library path: {}", ec.message());
            preflightFailure("Cannot resolve library path: " + ec.message(), libraryPath, ec);
            return 1;
        }
        const fs::path canonicalLibrary = fs::weakly_canonical(libraryIoPath, ec);
        if (ec || !fs::is_directory(canonicalLibrary, ec) || ec) {
            spdlog::error("Library path is not a readable directory: {}", pathToUtf8(libraryPath));
            preflightFailure("Library path is not a readable directory.", libraryPath, ec);
            return 1;
        }
        try {
            if (PlatformUtils::IsLinkOrReparsePoint(libraryPath)) {
                const auto linkError = std::make_error_code(std::errc::too_many_symbolic_link_levels);
                spdlog::error("Source library is a link or reparse point: '{}'.", pathToUtf8(libraryPath));
                preflightFailure("Source library is a link or reparse point; scan stopped.",
                    libraryPath, linkError);
                return 1;
            }
        }
        catch (const fs::filesystem_error& error) {
            spdlog::error("Cannot inspect source library link status: {}", error.what());
            preflightFailure(error.what(), libraryPath, error.code());
            return 1;
        }
        const fs::path canonicalTarget = fs::weakly_canonical(targetDirectory, ec);
        if (ec) {
            spdlog::error("Cannot resolve scan output '{}': {}", pathToUtf8(targetDirectory), ec.message());
            preflightFailure("Cannot resolve scan output: " + ec.message(), targetDirectory, ec);
            return 1;
        }
        if (isSameOrChildPath(canonicalTarget, canonicalLibrary) ||
            isSameOrChildPath(canonicalLibrary, canonicalTarget)) {
            spdlog::error("Scan output directory must not overlap the source library: '{}'.", pathToUtf8(targetDirectory));
            preflightFailure("Scan output directory overlaps the source library.", targetDirectory);
            return 1;
        }
        const Jobs::JobBinding job = jobFor ? jobFor(mediaEntry) : Jobs::JobBinding{};
        ScanReport scanReport;
        scanReport.runId = publication && !job.id.empty() ? job.id : std::to_string(
            std::chrono::system_clock::now().time_since_epoch().count());
        scanReport.status = "failed";
        scanReport.scanTier = AppSettingsJson::AppSetting()->ScanTier;
        scanReport.sourceRoot = pathToUtf8(libraryIoPath);
        scanReport.outputDirectory = pathToUtf8(targetDirectory);
        if (publication) {
            scanReport.sqliteCommitted = false;
            scanReport.excludedFolders = publication->excludedFolders;
            scanReport.catalogJsonOutcome = publication->exportJson ? "not-attempted" : "not-requested";
            scanReport.catalogArchiveOutcome = publication->exportArchives ? "not-attempted" : "not-requested";
        }
        const auto reportDirectory = publication ? publication->reportRoot / scanReport.runId : targetDirectory;
        FFmpeg::ScopedRunLogCapture unscopedFfmpegLogs("scan");
        const auto appendUnscopedFfmpegLogs = [&] {
            for (const auto& log : unscopedFfmpegLogs.TakeLogs()) {
                scanReport.diagnostics.push_back({
                    std::nullopt,
                    std::nullopt,
                    { log.stage, "ffmpeg", DiagnosticCode::FfmpegLogUnattributed, ParseDiagnosticSeverity(log.level).value(),
                        log.component + ": " + log.message },
                    std::nullopt
                });
            }
        };
        const auto writeFailureReport = [&](
            PlatformUtils::ScopedCurrentDirectory* outputAnchor) {
            appendUnscopedFfmpegLogs();
            scanReport.durationMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - startTime).count();
            if (!installScanReport(
                    reportDirectory, libraryIoPath, scanReport, publication ? nullptr : outputAnchor)) {
                spdlog::error("Scan diagnostics could not be saved to '{}'.",
                    pathToUtf8(reportDirectory / "scan-report.json"));
                scanReport.diagnostics.push_back({
                    std::nullopt, std::nullopt,
                    { "report", "filesystem", DiagnosticCode::ScanReportWriteFailed,
                        DiagnosticSeverity::Error, "Could not install the scan report at its normal location." },
                    pathToUtf8(reportDirectory / "scan-report.json")
                });
                writeFallbackScanReport(scanReport, mediaDirectoryList);
            }
        };
        const auto settings = AppSettingsJson::AppSetting();
        const bool useIncrementalCache = settings->Incremental && !fullRescan;
        RunLogging::PhaseProgress cacheProgress("Scan cache preparation", std::nullopt,
            "records", "Reading previous catalog", "scan.preparation");
        std::map<std::string, MediaRecord> cachedRecords;
        if (useIncrementalCache) {
            if (capturedAlbums == nullptr) {
                cachedRecords = loadCatalogCache(targetDirectory, libraryIoPath);
            }
            else if (!CatalogDatabase::ReadExtractionCache(sharedCatalogDatabasePath(*settings),
                         { mediaEntry.libraryId, *mediaEntry.mediaName, libraryIoPath, settings->ScanTier,
                             "full", settings->CatalogStorageKind, catalogExtractionFingerprint(*settings) },
                         cachedRecords)) {
                scanReport.diagnostics.push_back({
                    std::nullopt, std::nullopt,
                    { "cache", "catalog", DiagnosticCode::ScanFailed, DiagnosticSeverity::Error,
                        "Could not read the committed SQLite extraction cache." }
                });
                writeFailureReport(nullptr);
                return 1;
            }
        }
        if (useIncrementalCache) {
            spdlog::info("Incremental scan cache contains {} catalog record(s).",
                cachedRecords.size());
        }
        // Persistent scan job (F-014): checkpoints completed work without publishing a partial catalog.
        std::size_t checkpointRecords = 0;
        if (!job.id.empty() && job.resume) {
            checkpointRecords = loadScanCheckpoint(job.id, libraryIoPath, cachedRecords);
            spdlog::info("Resuming scan job {}: reusing {} checkpointed track record(s).",
                job.id, checkpointRecords);
        }
        cacheProgress.Advance(cachedRecords.size());
        cacheProgress.Finish();
        const auto* metadataCache = useIncrementalCache || checkpointRecords != 0 ? &cachedRecords : nullptr;
        Jobs::JobRun jobRun;
        std::optional<Jobs::ScopedJobActivity> jobActivity;
        std::size_t checkpointBatches = 0;
        bool paused = false;
        bool discoveryStoppedEarly = false;
        bool jsonStagingFailed = false;
        fs::path stagingRoot;
        try {
            if (!publication || publication->exportJson) {
                stagingRoot = makeScanStagingDirectory(libraryIoPath);
            }
        }
        catch (const fs::filesystem_error& error) {
            spdlog::error("Cannot create scan staging directory: {}", error.what());
            const auto affected = !error.path1().empty() ? error.path1() : error.path2();
            scanReport.diagnostics.push_back({
                std::nullopt, std::nullopt,
                { "discovery", "filesystem", DiagnosticCode::ScanStagingFailed, DiagnosticSeverity::Error, error.what() },
                affected.empty() ? std::nullopt : std::optional<std::string>(pathToUtf8(affected)),
                error.code().value(), error.code().category().name()
            });
            if (!publication) {
                writeFailureReport(nullptr);
                return 1;
            }
            jsonStagingFailed = true;
        }
        catch (const std::exception& error) {
            spdlog::error("Cannot create scan staging directory: {}", error.what());
            scanReport.diagnostics.push_back({
                std::nullopt,
                std::nullopt,
                { "discovery", "filesystem", DiagnosticCode::ScanStagingFailed, DiagnosticSeverity::Error, error.what() }
            });
            if (!publication) {
                writeFailureReport(nullptr);
                return 1;
            }
            jsonStagingFailed = true;
        }
        const auto cleanupStaging = [&] {
            if (stagingRoot.empty()) return;
            std::error_code cleanupError;
            fs::remove_all(stagingRoot, cleanupError);
            if (cleanupError) {
                spdlog::warn("Cannot clean scan staging directory '{}': {}",
                    pathToUtf8(stagingRoot), cleanupError.message());
            }
        };
        const fs::path stagedDirectory = stagingRoot / libraryName;
        if (!stagingRoot.empty()) fs::create_directories(stagedDirectory, ec);
        if (ec) {
            spdlog::error("Cannot create staging directory '{}': {}", pathToUtf8(stagedDirectory), ec.message());
            scanReport.diagnostics.push_back({
                std::nullopt,
                std::nullopt,
                { "serialization", "filesystem", DiagnosticCode::StagingDirectoryFailed, DiagnosticSeverity::Error, ec.message() },
                pathToUtf8(stagedDirectory), ec.value(), ec.category().name()
            });
            if (!publication) {
                writeFailureReport(nullptr);
                cleanupStaging();
                return 1;
            }
            ec.clear();
            jsonStagingFailed = true;
        }

        AlbumCollection ac;
        ScanManifestData scanManifest;
        scanManifest.excludedFolders = scanReport.excludedFolders;
        scanManifest.id = scanReport.runId;
        int count = 0;
        std::size_t processedAlbums = 0;
        std::unique_ptr<RunLogging::PhaseProgress> metadataProgress;
        // Error policy: tracks that failed in this session, and whether the run must stop without a job pause.
        std::atomic<std::size_t> sessionFailures{0};
        std::atomic<bool> errorLimitStop{false};
        const auto trackFailed = [&](const fs::path& track) {
            const auto failures = ++sessionFailures;
            if (!publication || !publication->continueOnError || publication->maxErrors == 0 ||
                failures != publication->maxErrors) return;
            spdlog::error("Catalog stopped after {} unreadable track(s) (latest: '{}').",
                failures, pathToUtf8(track));
            if (jobRun.Active()) Jobs::PauseController::Request(Jobs::PauseScope::Item, "error-limit");
            else errorLimitStop = true;
        };
        try {
            if (!job.id.empty()) {
                std::string jobError;
                if (!jobRun.Begin(job, publication ? "catalog" : "scan", libraryIoPath, targetDirectory,
                        static_cast<std::size_t>(scanReport.discovery.albums), 0, jobError)) {
                    throw std::runtime_error("Cannot start job " + job.id + ": " + jobError);
                }
                jobActivity.emplace();
            }
            std::size_t discoveryPolls = 0;
            const auto pauseRequested = [&] {
                if (!jobRun.Active()) return false;
                if ((++discoveryPolls % 256 == 0) &&
                    Jobs::PauseController::Requested() == Jobs::PauseScope::None) {
                    Jobs::CheckOutputResources(Jobs::ScanCheckpointDirectory(job.id).parent_path());
                }
                return Jobs::PauseController::Requested() != Jobs::PauseScope::None;
            };
            const auto writeBatch = [&](const MediaAlbumListPtr& albumListPtr) {
                spdlog::debug("Received batch with {} albums", albumListPtr->size());
                if (errorLimitStop) return;
                const int countBefore = count;
                if (bIncludeMetadata) {
                    if (!metadataProgress) {
                        metadataProgress = std::make_unique<RunLogging::PhaseProgress>(
                            "Scan metadata and decode", scanReport.discovery.tracks,
                            "tracks processed", "", "scan.metadata");
                    }
                    metadataProgress->SetDetail("Reading metadata and requested scan tier");
                    spdlog::debug("Reading metadata for {} album(s).", albumListPtr->size());
                    // Discovery has counted every album before the first batch, so progress spans all batches.
                    const auto totalAlbums = (std::max)(static_cast<std::size_t>(scanReport.discovery.albums),
                        processedAlbums + albumListPtr->size());
                    std::mutex claimMutex;
                    std::set<fs::path> startedAlbums;
                    const auto mayStart = [&](const fs::path& track) {
                        if (errorLimitStop) return false;
                        if (!jobRun.Active()) return true;
                        std::lock_guard lock(claimMutex);
                        const auto scope = Jobs::PauseController::Requested();
                        const auto album = track.parent_path();
                        if (scope == Jobs::PauseScope::None) {
                            startedAlbums.insert(album);
                            return true;
                        }
                        return scope == Jobs::PauseScope::Album && startedAlbums.contains(album);
                    };
                    ac.ImportMetadata(albumListPtr, processedAlbums, totalAlbums,
                        settings->UseAsyncMetadataReads,
                        metadataCache, metadataProgress.get(), libraryIoPath, mayStart,
                        [&](const fs::path& track, const MediaRecord& record) {
                            if (jobRun.Active()) {
                                jobRun.Log().Scanned(Jobs::ItemKey(libraryIoPath, track),
                                    SerializeMediaRecord(record));
                            }
                        }, trackFailed);
                    if (jobRun.Active() &&
                        Jobs::PauseController::Requested() != Jobs::PauseScope::None) {
                        paused = true;
                        // Only fully processed records may be reused. Unclaimed tracks (or metadata-only
                        // records waiting for a decode tier) are deliberately read again on resume.
                        for (auto& album : *albumListPtr) {
                            std::erase_if(album.trackList, [&](const auto& track) {
                                return !track.catalogRecord || track.catalogRecord->scanTier != settings->ScanTier;
                            });
                        }
                        std::erase_if(*albumListPtr, [](const auto& album) { return album.trackList.empty(); });
                        if (albumListPtr->empty()) return;
                    }
                }
                processedAlbums += albumListPtr->size();
                for (auto& album : *albumListPtr) {
                    album.scanManifestId = scanManifest.id;
                    if (publication) {
                        for (const auto& track : album.trackList) {
                            const auto& diagnostics = !track.diagnostics.empty() || !track.catalogRecord
                                ? track.diagnostics : track.catalogRecord->diagnostics;
                            const auto error = std::ranges::find_if(diagnostics, [](const auto& diagnostic) {
                                return diagnostic.severity == DiagnosticSeverity::Error;
                            });
                            if (error != diagnostics.end()) {
                                RunLogging::EmitDiagnostic({ "catalog-track-failed",
                                    error->code + ": " + error->message,
                                    pathToUtf8(libraryIoPath / album.path.path() / track.trackPath),
                                    { "Review this track or album in Repair; the source remains read-only." } });
                            }
                        }
                    }
                }
                ac.SortAlbums(albumListPtr, { { SortBy::AlbumArtist, true } });
                if (capturedAlbums != nullptr) {
                    auto& captured = (*capturedAlbums)[libraryIndex];
                    captured.insert(captured.end(), albumListPtr->begin(), albumListPtr->end());
                }
                if (publication) {
                    if (jobRun.Active()) {
                        for (const auto& album : *albumListPtr) {
                            jobRun.Progress(Jobs::ItemKey(libraryIoPath, album.path.path()), false);
                        }
                    }
                    if (!publication->exportJson || jsonStagingFailed) {
                        for (const auto& album : *albumListPtr) {
                            const auto& albumPath = album.path.path();
                            for (const auto& track : album.trackList) {
                                const auto trackPath = albumPath / track.trackPath;
                                const auto append = [&](const auto& diagnostics) {
                                    for (const auto& diagnostic : diagnostics) {
                                        scanReport.diagnostics.push_back({pathToUtf8(albumPath), pathToUtf8(trackPath),
                                            diagnostic, std::nullopt,
                                            diagnostic.nativeErrorCode, diagnostic.nativeErrorCategory});
                                    }
                                };
                                append(track.diagnostics);
                                if (track.catalogRecord) append(track.catalogRecord->diagnostics);
                            }
                        }
                        return;
                    }
                }
                std::ofstream output;
                fs::path outputPath;
                std::uint64_t outputBytes = 0;
                std::size_t outputAlbums = 0;
                const auto reportWriteFailure = [&](const std::string& message,
                    const std::optional<fs::path>& albumPath = std::nullopt) {
                    scanReport.diagnostics.push_back({
                        albumPath ? std::optional<std::string>(pathToUtf8(*albumPath)) : std::nullopt,
                        std::nullopt,
                        { "serialization", "filesystem", DiagnosticCode::StagedJsonWriteFailed,
                            DiagnosticSeverity::Error, message },
                        pathToUtf8(outputPath)
                    });
                };
                const auto finishOutput = [&] {
                    if (!output.is_open()) return true;
                    output.put(']');
                    output.close();
                    if (!output) {
                        spdlog::error("Failed to write or close staged album JSON.");
                        reportWriteFailure("Failed to write or close staged album JSON.");
                        return false;
                    }
                    ++scanReport.batchesStaged;
                    outputAlbums = 0;
                    outputBytes = 0;
                    return true;
                };
                const auto writeAlbum = [&](const fs::path& albumPath,
                    const std::optional<fs::path>& trackPath, const std::string& json,
                    std::size_t trackCount, bool lastFragment) {
                    const auto albumBytes = static_cast<std::uint64_t>(json.size());
                    const auto target = settings->JsonBatchTargetBytes;
                    if (target > 0 && (target < 2 || albumBytes > target - 2)) {
                        spdlog::error("Track record exceeds the configured JSON byte limit: '{}'.",
                            pathToUtf8(trackPath.value_or(albumPath)));
                        scanReport.diagnostics.push_back({
                            pathToUtf8(albumPath),
                            trackPath ? std::optional<std::string>(pathToUtf8(*trackPath)) : std::nullopt,
                            { "serialization", "catalog", DiagnosticCode::TrackExceedsBatchLimit,
                                DiagnosticSeverity::Error, "Track record cannot fit the JSON batch byte limit." }
                        });
                        return false;
                    }
                    if (outputAlbums > 0 && target > 0 &&
                        (outputBytes >= target || albumBytes >= target - outputBytes ||
                            target - outputBytes - albumBytes < 2)) {
                        if (!finishOutput()) return false;
                    }
                    if (!output.is_open()) {
                        outputPath = mediaEntry.getMediaJsonPath(stagingRoot, ++count);
                        output.open(outputPath, std::ios::binary | std::ios::trunc);
                        if (!output) {
                            spdlog::error("Cannot open staged JSON '{}'.", pathToUtf8(outputPath));
                            reportWriteFailure("Cannot open staged album JSON.", albumPath);
                            return false;
                        }
                        output.put('[');
                        outputBytes = 1;
                    }
                    if (outputAlbums > 0) {
                        output.put(',');
                        ++outputBytes;
                    }
                    output.write(json.data(), static_cast<std::streamsize>(json.size()));
                    if (!output) {
                        spdlog::error("Cannot write staged album JSON for '{}'.", pathToUtf8(albumPath));
                        reportWriteFailure("Cannot write staged album JSON.", albumPath);
                        return false;
                    }
                    outputBytes += albumBytes;
                    ++outputAlbums;
                    scanReport.tracksSerialized += trackCount;
                    if (lastFragment) ++scanReport.albumsSerialized;
                    return true;
                };
                const auto writeAlbumStream = [&](const fs::path& albumPath,
                    const AlbumCollection::AlbumJsonStreamWriter& serializer,
                    std::size_t trackCount) {
                    if (!output.is_open()) {
                        outputPath = mediaEntry.getMediaJsonPath(stagingRoot, ++count);
                        output.open(outputPath, std::ios::binary | std::ios::trunc);
                        if (!output) {
                            spdlog::error("Cannot open staged JSON '{}'.", pathToUtf8(outputPath));
                            reportWriteFailure("Cannot open staged album JSON.", albumPath);
                            return false;
                        }
                        output.put('[');
                        outputBytes = 1;
                    }
                    if (outputAlbums > 0) output.put(',');
                    if (!output || !serializer(output) || !output) {
                        spdlog::error("Cannot stream staged album JSON for '{}'.", pathToUtf8(albumPath));
                        reportWriteFailure("Cannot stream staged album JSON.", albumPath);
                        return false;
                    }
                    ++outputAlbums;
                    scanReport.tracksSerialized += trackCount;
                    ++scanReport.albumsSerialized;
                    return true;
                };
                if (!ac.SaveAlbumsToJSON(albumListPtr, libraryIoPath, writeAlbum,
                    settings->JsonBatchTargetBytes, pathToUtf8(stagingRoot.filename()),
                    &scanReport.diagnostics, writeAlbumStream) || !finishOutput()) {
                    if (!publication) throw std::runtime_error("Failed to write an album JSON file.");
                    jsonStagingFailed = true;
                    return;
                }
                if (metadataProgress) metadataProgress->SetDetail("Serializing catalog and archiving metadata");
                if (archiveFormat != MetadataSidecarFormat::None && !archiveBatchMetadata(
                        *albumListPtr, libraryIoPath, stagedDirectory,
                                        scanManifest, archiveFormat, scanReport.diagnostics)) {
                    throw std::runtime_error("Failed to create a verified native FLAC metadata archive.");
                }
                if (jobRun.Active() && !publication) {
                    std::vector<fs::path> parts;
                    for (int part = countBefore + 1; part <= count; ++part) {
                        parts.push_back(mediaEntry.getMediaJsonPath(stagingRoot, part));
                    }
                    if (!saveScanCheckpoint(job.id, jobRun.Record().sessions, ++checkpointBatches, parts)) {
                        // The scan itself is unaffected; only resume would rescan this batch.
                        spdlog::warn("Cannot checkpoint scan batch {} of job {}.", checkpointBatches, job.id);
                    }
                    for (const auto& album : *albumListPtr) {
                        jobRun.Progress(Jobs::ItemKey(libraryIoPath, album.path.path()), false);
                    }
                }
            };
            if (preview || catalogDiscovery) {
                auto& discovery = catalogDiscovery ? catalogDiscovery->counts : preparedDiscovery[libraryIndex];
                auto& batches = catalogDiscovery ? catalogDiscovery->batches : preparedAlbums[libraryIndex];
                scanReport.discovery.skippedDepthFolders =
                    std::move(discovery.skippedDepthFolders);
                scanReport.discovery.audioByExtension = std::move(discovery.audioByExtension);
                scanReport.discovery.skippedByExtension = std::move(discovery.skippedByExtension);
                scanReport.discovery.skippedFiles = std::move(discovery.skippedFiles);
                for (const auto& albums : batches) {
                    scanReport.discovery.albums += albums->size();
                    for (const auto& album : *albums) {
                        scanReport.discovery.tracks += album.trackList.size();
                    }
                }
                for (const auto& albums : batches) {
                    // Pause only when another batch remains, so a paused job always has work left.
                    if (pauseRequested()) {
                        paused = true;
                        break;
                    }
                    writeBatch(albums);
                    if (paused) break;
                }
                batches.clear();
            }
            else {
                for (auto albums : ac.LoadAlbumsCo(
                    libraryIoPath, false, settings->AlbumsSplitThreshold, &scanReport.discovery,
                    pauseRequested, &discoveryStoppedEarly, job.resume,
                    publication ? publication->excludedFolders : SourceFolderScope::Folders{})) {
                    if (jobRun.Active() && !jobRun.SetTotal(scanReport.discovery.albums)) {
                        throw std::runtime_error("Cannot persist scan discovery total for job " + job.id);
                    }
                    // Pause only when another batch remains, so a paused job always has work left.
                    if (pauseRequested()) {
                        paused = true;
                        break;
                    }
                    writeBatch(albums);
                    if (paused) break;
                }
                if (discoveryStoppedEarly) paused = true;
            }
            if (metadataProgress) metadataProgress->Finish(!paused);
        }
        catch (const std::filesystem::filesystem_error& e) {
            spdlog::error("Filesystem error: {}", e.what());
            const auto affected = !e.path1().empty() ? e.path1() : e.path2();
            std::error_code typeError;
            const bool isTrackPath = !affected.empty() &&
                fs::is_regular_file(affected, typeError) && !typeError &&
                MediaTrack::IsFileAcceptedAudioFile(affected);
            scanReport.diagnostics.push_back({
                isTrackPath ? std::optional<std::string>(pathToUtf8(affected.parent_path())) : std::nullopt,
                isTrackPath ? std::optional<std::string>(pathToUtf8(affected)) : std::nullopt,
                { "scan", "filesystem", DiagnosticCode::ScanFilesystemFailed, DiagnosticSeverity::Error, e.what() },
                affected.empty() ? std::nullopt
                    : std::optional<std::string>(pathToUtf8(affected)),
                e.code().value(), e.code().category().name()
            });
            writeFailureReport(nullptr);
            cleanupStaging();
            return 1;
        }
        catch (const std::exception& e) {
            spdlog::error("General error: {}", e.what());
            scanReport.diagnostics.push_back({
                std::nullopt,
                std::nullopt,
                { "scan", "catalog", DiagnosticCode::ScanFailed, DiagnosticSeverity::Error, e.what() }
            });
            writeFailureReport(nullptr);
            cleanupStaging();
            return 1;
        }
        if (paused) {
            // Nothing is published: the previous catalog stays in place and checkpointed batches are reused.
            cleanupStaging();
            const auto reason = Jobs::PauseController::Reason();
            jobRun.Paused(reason);
            spdlog::warn("Scan paused ({}) after {} of {} album(s); the existing catalog in '{}' is unchanged.",
                reason.empty() ? "user" : reason, processedAlbums, scanReport.discovery.albums,
                pathToUtf8(targetDirectory));
            if (reason == "low-disk-space") {
                spdlog::warn("Free space on the job state drive is below {} MiB.", Jobs::MinimumFreeBytes / (1024 * 1024));
            }
            spdlog::info("Resume with: AudioLibraryToolkit resume {}", job.id);
            if (summary) {
                summary->pausedJob = job.id;
                for (std::size_t rest = libraryIndex + 1; rest < mediaDirectoryList.size(); ++rest) {
                    summary->notStarted.push_back(pathFromUtf8(mediaDirectoryList[rest].mediaPath));
                }
            }
            return ScanPausedResult;
        }
        for (const auto& folder : scanReport.discovery.skippedDepthFolders) {
            scanReport.diagnostics.push_back({
                std::nullopt, std::nullopt,
                { "discovery", "filesystem", DiagnosticCode::ScanDepthLimitSkipped, DiagnosticSeverity::Warning,
                    "Folder exceeds RecursionDirectorySearchDepth " +
                        std::to_string(settings->RecursionDirectorySearchDepth) +
                        "; it and its subfolders were not scanned." },
                pathToUtf8(folder)
            });
        }
        if (count == 0 && !publication) {
            spdlog::error("No albums found; preserving existing output at '{}'.", pathToUtf8(targetDirectory));
            scanReport.diagnostics.push_back({
                std::nullopt,
                std::nullopt,
                { "discovery", "catalog", DiagnosticCode::NoAlbumsFound, DiagnosticSeverity::Error,
                    "No albums found; existing generated JSON was preserved." }
            });
            writeFailureReport(nullptr);
            cleanupStaging();
            return 1;
        }
        bool partial = false;
        std::size_t failedTracks = 0;
        if (publication) {
            auto& albums = (*capturedAlbums)[libraryIndex];
            const auto trackComplete = [](const auto& track) {
                return !track.LastErroString && track.catalogRecord && track.catalogRecord->sampleRateHz > 0 &&
                    track.catalogRecord->channels > 0;
            };
            const auto complete = [&](const auto& album) {
                return std::ranges::all_of(album.trackList, trackComplete);
            };
            std::vector<CatalogFileFailure> failures;
            if (errorLimitStop) {
                scanReport.diagnostics.push_back({
                    std::nullopt, std::nullopt,
                    { "catalog", "catalog", "catalog-error-limit-reached", DiagnosticSeverity::Error,
                        "The catalog stopped after " + std::to_string(publication->maxErrors) +
                        " unreadable track(s). The prior SQLite catalog was not replaced." }
                });
                writeFailureReport(nullptr);
                cleanupStaging();
                return 1;
            }
            if (publication->continueOnError) {
                for (auto& album : albums) {
                    const auto& albumPath = album.path.path();
                    std::erase_if(album.trackList, [&](const auto& track) {
                        if (trackComplete(track)) return false;
                        CatalogFileFailure failure;
                        failure.path = (albumPath / track.trackPath).lexically_normal();
                        failure.album = albumPath;
                        failure.stage = "metadata";
                        failure.code = "extraction-incomplete";
                        const auto& diagnostics = !track.diagnostics.empty() || !track.catalogRecord
                            ? track.diagnostics : track.catalogRecord->diagnostics;
                        const auto error = std::ranges::find_if(diagnostics, [](const auto& diagnostic) {
                            return diagnostic.severity == DiagnosticSeverity::Error;
                        });
                        if (error != diagnostics.end()) {
                            failure.stage = error->stage;
                            failure.code = error->code;
                            failure.message = error->message;
                        }
                        else if (track.LastErroString) failure.message = *track.LastErroString;
                        else failure.message = "No audio stream properties could be read.";
                        failures.push_back(std::move(failure));
                        return true;
                    });
                }
                std::erase_if(albums, [](const auto& album) { return album.trackList.empty(); });
            }
            if (!std::ranges::all_of(albums, complete) || !publication->commit(albums, failures)) {
                if (publication->canceled && publication->canceled()) {
                    cleanupStaging();
                    return jobRun.Finished("abandoned") ? 0 : 1;
                }
                scanReport.diagnostics.push_back({
                    std::nullopt, std::nullopt,
                    { "catalog", "catalog", DiagnosticCode::ScanFailed, DiagnosticSeverity::Error,
                        "The current extraction could not be committed. The prior SQLite catalog was not replaced." }
                });
                writeFailureReport(nullptr);
                cleanupStaging();
                return 1;
            }
            scanReport.sqliteCommitted = true;
            failedTracks = failures.size();
            if (!failures.empty()) {
                // Completed with errors: never reported as plain success, so the failures are reviewed.
                partial = true;
                spdlog::error("Catalog committed without {} unreadable track(s); they are recorded for review and retry.",
                    failures.size());
                scanReport.diagnostics.push_back({
                    std::nullopt, std::nullopt,
                    { "catalog", "catalog", "catalog-tracks-failed", DiagnosticSeverity::Error,
                        "SQLite committed without " + std::to_string(failures.size()) +
                        " unreadable track(s). Their previous records, if any, were kept; review and retry them "
                        "from the catalog failures list." }
                });
            }
            if (publication->exportArchives) {
                const bool archived = publication->exportArchives(albums, libraryIoPath, scanReport);
                scanReport.catalogArchiveOutcome = archived ? "installed" : "failed";
                partial = partial || !archived;
            }
            // Until verified installation succeeds, all subsequent JSON publication errors leave this outcome failed.
            if (publication->exportJson) scanReport.catalogJsonOutcome = "failed";
            if (publication->exportJson && !jsonStagingFailed && count == 0) {
                const auto emptyBatch = mediaEntry.getMediaJsonPath(stagingRoot, ++count);
                std::ofstream emptyOutput(emptyBatch, std::ios::binary);
                emptyOutput << "[]";
                emptyOutput.close();
                jsonStagingFailed = !emptyOutput;
            }
            if (!publication->exportJson || jsonStagingFailed) {
                if (jsonStagingFailed || (publication->exportJson && count == 0)) {
                    partial = true;
                    scanReport.diagnostics.push_back({
                        std::nullopt, std::nullopt,
                        { "serialization", "catalog", DiagnosticCode::StagedJsonWriteFailed, DiagnosticSeverity::Error,
                            "SQLite committed, but no complete JSON export was staged." }
                    });
                }
                appendUnscopedFfmpegLogs();
                scanReport.status = partial ? "failed" : "completed";
                scanReport.durationMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - startTime).count();
                if (!installScanReport(reportDirectory, libraryIoPath, scanReport)) {
                    writeFallbackScanReport(scanReport, mediaDirectoryList);
                    partial = true;
                }
                cleanupStaging();
                jobRun.Finished("completed");
                if (partial) logCatalogPartial(failedTracks);
                return partial ? 1 : 0;
            }
        }
        for (const auto& [format, unsupportedCount] : scanManifest.unsupportedFormats) {
            scanReport.diagnostics.push_back({
                std::nullopt, std::nullopt,
                { "metadata_archive", "catalog", "metadata_archive_unsupported",
                    DiagnosticSeverity::Warning,
                    "Byte-exact metadata archives are native-FLAC-only; " +
                        std::to_string(unsupportedCount) + " track(s) in format '" + format +
                        "' were not archived." }
            });
        }
        RunLogging::PhaseProgress outputProgress("Scan manifest and publication", std::nullopt,
            "outputs", "", "scan.publication");
        if (!writeScanManifest(stagedDirectory, scanManifest, archiveFormat)) {
            scanReport.diagnostics.push_back({
                std::nullopt, std::nullopt,
                { "manifest", "filesystem", DiagnosticCode::ScanManifestInvalid,
                    DiagnosticSeverity::Error, "Could not write a complete scan manifest." }
            });
            writeFailureReport(nullptr);
            cleanupStaging();
            if (publication) {
                spdlog::error("SQLite catalog committed, but JSON export failed.");
                jobRun.Finished("completed");
            }
            return 1;
        }
        PlatformUtils::ScopedCurrentDirectory targetDirectoryAnchor;
        if (!targetDirectoryAnchor.EnterValidatedDirectory(
                targetDirectory, libraryIoPath, true)) {
            scanReport.diagnostics.push_back({
                std::nullopt,
                std::nullopt,
                { "installation", "filesystem", DiagnosticCode::OutputDirectoryUnavailable, DiagnosticSeverity::Error,
                    "Cannot safely enter the scan output directory." }
            });
            writeFailureReport(nullptr);
            cleanupStaging();
            if (publication) {
                spdlog::error("SQLite catalog committed, but JSON export failed.");
                jobRun.Finished("completed");
            }
            return 1;
        }
        const auto anchoredTargetDirectory = targetDirectoryAnchor.ResolvePath(".");
        const bool installed = installGeneratedFiles(stagedDirectory, anchoredTargetDirectory);
        const bool targetStillAnchored = targetDirectoryAnchor.IsAnchored(targetDirectory);
        if (!installed || !targetStillAnchored) {
            if (!targetStillAnchored) {
                spdlog::error("Scan output directory changed during installation.");
            }
            scanReport.diagnostics.push_back({
                std::nullopt,
                std::nullopt,
                { "installation", "filesystem", DiagnosticCode::GeneratedJsonInstallFailed, DiagnosticSeverity::Error,
                    targetStillAnchored
                        ? "Could not install generated JSON files."
                        : "Scan output directory changed during installation." }
            });
            writeFailureReport(targetStillAnchored ? &targetDirectoryAnchor : nullptr);
            if (!targetDirectoryAnchor.Restore()) {
                spdlog::error("Cannot restore the working directory after scan installation.");
            }
            cleanupStaging();
            if (publication) {
                spdlog::error("SQLite catalog committed, but JSON export failed.");
                jobRun.Finished("completed");
            }
            return 1;
        }
        if (summary) {
            summary->completed += count;
        }
        scanReport.batchesInstalled = scanReport.batchesStaged;
        if (publication) scanReport.catalogJsonOutcome = "installed";
        appendUnscopedFfmpegLogs();
        scanReport.status = partial ? "failed" : "completed";
        scanReport.durationMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - startTime).count();
        if (publication && !targetDirectoryAnchor.Restore()) {
            spdlog::error("Cannot release the scan output anchor before publishing the catalog report.");
            partial = true;
        }
        if (!installScanReport(reportDirectory, libraryIoPath, scanReport,
                publication ? nullptr : &targetDirectoryAnchor)) {
            spdlog::warn("Scan completed, but its diagnostics report could not be updated.");
            scanReport.diagnostics.push_back({
                std::nullopt, std::nullopt,
                { "report", "filesystem", DiagnosticCode::ScanReportWriteFailed,
                    DiagnosticSeverity::Error, "Could not install the scan report at its normal location." },
                pathToUtf8(targetDirectory / "scan-report.json")
            });
            writeFallbackScanReport(scanReport, mediaDirectoryList);
            if (publication) partial = true;
        }
        if (!targetDirectoryAnchor.Restore()) {
            spdlog::error("Cannot restore the working directory after scan installation.");
            if (publication) partial = true;
        }
        cleanupStaging();
        jobRun.Finished("completed");
        outputProgress.Finish();
        spdlog::info("Wrote {} JSON part(s) to '{}'; scan took {} ms.",
            count,
            pathToUtf8(targetDirectory),
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - startTime).count());
        ++libraryIndex;
        if (partial) {
            logCatalogPartial(failedTracks);
            return 1;
        }
    }

    return 0;
}





namespace
{
void writeJsonString(rapidjson::PrettyWriter<rapidjson::StringBuffer>& writer, const std::string& value)
{
    writer.String(value.data(), static_cast<rapidjson::SizeType>(value.size()));
}

std::string duplicateIdentityKey(const fs::path& canonical)
{
#ifdef _WIN32
    auto text = canonical.native();
    std::ranges::transform(text, text.begin(), [](wchar_t character) {
        return static_cast<wchar_t>(std::towlower(character));
    });
    return pathToUtf8(fs::path(text));
#else
    return pathToUtf8(canonical);
#endif
}

// Descriptive provenance only; readers must not use it to authorize moves.
struct DuplicateReportContext
{
    struct Collection
    {
        fs::path catalogPath;
        fs::path sourcePath;
        std::size_t albums = 0;
        std::size_t tracks = 0;
        std::string libraryUid;
        // Committed snapshot that ReadAlbums verified for the loaded records.
        std::string runId;
        std::string committedUtc;
        std::string profile;
        std::uint64_t generation = 0;
        SourceFolderScope::Folders excludedFolders;
    };
    std::string createdUtc;
    std::vector<Collection> collections;
    // Album path (as loaded) to its collection index, for per-collection group counts.
    std::map<std::string, std::size_t> albumCollections;
    DuplicateMatcher::Options matching;
};

bool writeDuplicateReport(const fs::path& reportPath, const char* status,
    const DirectoryContentEntryList& albums, const DuplicateMatcher::Result& matches,
    const std::map<std::size_t, std::string>& albumDetails, const DuplicateReportContext& context)
{
    rapidjson::StringBuffer buffer;
    rapidjson::PrettyWriter<rapidjson::StringBuffer> writer(buffer);
    const auto albumPath = [&](std::size_t index) { return pathToUtf8(albums[index].path.path()); };
    const auto trackPath = [&](std::size_t album, std::size_t track) {
        return pathToUtf8(albums[album].path.path() / albums[album].trackList[track].trackPath);
    };
    const auto& stats = matches.statistics;
    std::vector<std::size_t> albumsInGroups(context.collections.size());
    std::vector<std::size_t> groupsWithCollection(context.collections.size());
    for (const auto& group : matches.groups) {
        std::set<std::size_t> groupCollections;
        for (const auto album : group.albums) {
            if (const auto found = context.albumCollections.find(albumPath(album));
                found != context.albumCollections.end()) {
                ++albumsInGroups[found->second];
                groupCollections.insert(found->second);
            }
        }
        for (const auto collection : groupCollections) ++groupsWithCollection[collection];
    }
    writer.StartObject();
    writer.Key("schemaVersion"); writer.Int(1);
    writer.Key("status"); writer.String(status);
    writer.Key("context");
    writer.StartObject();
    writer.Key("createdUtc"); writeJsonString(writer, context.createdUtc);
    writer.Key("collections");
    writer.StartArray();
    for (std::size_t index = 0; index < context.collections.size(); ++index) {
        const auto& collection = context.collections[index];
        writer.StartObject();
        writer.Key("catalogPath"); writeJsonString(writer, pathToUtf8(collection.catalogPath));
        writer.Key("libraryId"); writeJsonString(writer, collection.libraryUid);
        writer.Key("sourcePath"); writeJsonString(writer, pathToUtf8(collection.sourcePath));
        writer.Key("catalogRunId"); writeJsonString(writer, collection.runId);
        writer.Key("catalogCommittedUtc"); writeJsonString(writer, collection.committedUtc);
        writer.Key("catalogProfile"); writeJsonString(writer, collection.profile);
        writer.Key("catalogGeneration"); writer.Uint64(collection.generation);
        if (!collection.excludedFolders.empty()) {
            writer.Key("excludedFolders");
            writeFolderExclusions(writer, collection.excludedFolders);
        }
        writer.Key("albums"); writer.Uint64(collection.albums);
        writer.Key("tracks"); writer.Uint64(collection.tracks);
        writer.Key("albumsInGroups"); writer.Uint64(albumsInGroups[index]);
        writer.Key("groups"); writer.Uint64(groupsWithCollection[index]);
        writer.EndObject();
    }
    writer.EndArray();
    const auto& matching = context.matching;
    writer.Key("matching");
    writer.StartObject();
    writer.Key("durationTolerancePercent"); writer.Double(matching.durationTolerancePercent);
    writer.Key("durationToleranceSeconds"); writer.Double(matching.durationToleranceSeconds);
    writer.Key("minMatchingTracks"); writer.Uint64(matching.minMatchingTracks);
    writer.Key("fuzzyNames"); writer.Bool(matching.fuzzyNames);
    writer.Key("stripEditionText"); writer.Bool(matching.stripEditionText);
    writer.Key("partialMatches"); writer.Bool(matching.partialMatches);
    writer.Key("partialMinCoverage"); writer.Double(matching.partialMinCoverage);
    writer.EndObject();
    writer.EndObject();
    writer.Key("statistics");
    writer.StartObject();
    for (const auto& [name, value] : std::initializer_list<std::pair<const char*, std::size_t>>{
            { "albumsLoaded", stats.loaded }, { "aliasesExcluded", stats.aliasesExcluded },
            { "emptyAlbumsExcluded", stats.emptyExcluded }, { "albumsConsidered", stats.considered },
            { "candidatePairsEvaluated", stats.candidatePairs }, { "pairsReported", stats.reportedPairs },
            { "exact", stats.exact }, { "strong", stats.strong }, { "probable", stats.probable },
            { "partial", stats.partial }, { "groups", stats.groups },
            { "skippedMd5Buckets", stats.skippedMd5Buckets } }) {
        writer.Key(name);
        writer.Uint64(value);
    }
    writer.EndObject();
    writer.Key("aliases");
    writer.StartArray();
    for (const auto& alias : matches.aliases) {
        writer.StartObject();
        writer.Key("excluded"); writeJsonString(writer, albumPath(alias.excluded));
        writer.Key("kept"); writeJsonString(writer, albumPath(alias.kept));
        writer.Key("contentDiffers"); writer.Bool(alias.contentDiffers);
        writer.EndObject();
    }
    writer.EndArray();
    writer.Key("groups");
    writer.StartArray();
    for (const auto& group : matches.groups) {
        writer.StartObject();
        writer.Key("albums");
        writer.StartArray();
        for (const auto album : group.albums) writeJsonString(writer, albumPath(album));
        writer.EndArray();
        writer.Key("albumDetails");
        writer.StartArray();
        for (const auto album : group.albums) {
            if (const auto found = albumDetails.find(album); found != albumDetails.end()) {
                rapidjson::Document details;
                details.Parse(found->second.c_str());
                if (details.HasParseError()) {
                    spdlog::error("Cannot serialize duplicate album details.");
                    return false;
                }
                details.Accept(writer);
            }
        }
        writer.EndArray();
        writer.Key("pairs");
        writer.StartArray();
        for (const auto pairIndex : group.pairs) {
            const auto& pair = matches.pairs[pairIndex];
            const auto& evaluation = pair.evaluation;
            writer.StartObject();
            writer.Key("album1"); writeJsonString(writer, albumPath(pair.first));
            writer.Key("album2"); writeJsonString(writer, albumPath(pair.second));
            writer.Key("confidence"); writer.String(DuplicateMatcher::ConfidenceName(evaluation.confidence));
            writer.Key("evidence");
            writer.StartArray();
            for (const auto& evidence : evaluation.evidence) writeJsonString(writer, evidence);
            writer.EndArray();
            writer.Key("trackPairs");
            writer.StartArray();
            for (const auto& tracks : evaluation.trackPairs) {
                writer.StartObject();
                writer.Key("track1"); writeJsonString(writer, trackPath(pair.first, tracks.first));
                writer.Key("track2"); writeJsonString(writer, trackPath(pair.second, tracks.second));
                writer.Key("method"); writer.String(tracks.method);
                writer.EndObject();
            }
            writer.EndArray();
            writer.Key("unmatchedTracks");
            writer.StartArray();
            for (const auto track : evaluation.unmatchedFirst) writeJsonString(writer, trackPath(pair.first, track));
            for (const auto track : evaluation.unmatchedSecond) writeJsonString(writer, trackPath(pair.second, track));
            writer.EndArray();
            writer.EndObject();
        }
        writer.EndArray();
        writer.EndObject();
    }
    writer.EndArray();
    writer.EndObject();

    const auto temporary = uniqueSiblingPath(reportPath, "-duplicate-report.tmp");
    std::error_code ec;
    {
        std::ofstream file(temporary, std::ios::binary | std::ios::out);
        file.write(buffer.GetString(), static_cast<std::streamsize>(buffer.GetSize()));
        file.close();
        if (!file) {
            spdlog::error("Cannot write duplicate report '{}'.", pathToUtf8(temporary));
            fs::remove(temporary, ec);
            return false;
        }
    }
    if (!MediaConversionTask::InstallOutputFile(temporary, reportPath, false)) {
        spdlog::error("Cannot publish duplicate report without overwriting an existing file '{}'.",
            pathToUtf8(reportPath));
        fs::remove(temporary, ec);
        return false;
    }
    spdlog::info("Duplicate report written: '{}'.", pathToUtf8(reportPath));
    return true;
}
}

DuplicateMatcher::Options effectiveDuplicateOptions()
{
    const auto settings = AppSettingsJson::AppSetting();
    DuplicateMatcher::Options options;
    options.durationTolerancePercent = settings->SizeMatchPercentageThreshold;
    options.durationToleranceSeconds = settings->DuplicateDurationToleranceSeconds;
    options.minMatchingTracks = static_cast<std::size_t>((std::max)(1, settings->MinMatchingTracksForDuplicate));
    options.fuzzyNames = settings->DuplicateFuzzyNames;
    options.stripEditionText = settings->DuplicateStripEditionText;
    options.partialMatches = settings->DuplicatePartialMatches;
    options.partialMinCoverage = settings->DuplicatePartialMinCoverage;
    return options;
}

int ProcessCatalogDuplicateAlbums(const DirectoryContentEntryList& catalogAlbums, bool openDuplicateFolders,
    ManualOperationSummary* summary = nullptr, const DuplicateReview::Options* review = nullptr,
    const fs::path& reportPath = {}, const std::vector<fs::path>* quarantinePaths = nullptr,
    const std::vector<CatalogLibraryInfo>& catalogLibraries = {}, const fs::path& databasePath = {},
    const SourceFolderScope::Libraries& exclusions = {})
{
	AlbumCollection albumCollection;
	std::shared_ptr<DirectoryContentEntryList> albumListPtr = std::make_shared<DirectoryContentEntryList>();

    // A committed but empty library is a valid input with zero candidates; only a missing selection fails.
    if (catalogAlbums.empty() && catalogLibraries.empty()) {
        spdlog::error("No committed catalogs were selected for duplicate matching.");
        return 1;
    }
    if (catalogAlbums.empty()) {
        spdlog::info("Selected catalogs contain no current albums; there are no duplicate candidates.");
    }
    if (!reportPath.empty()) {
        std::error_code ec;
        if (fs::exists(reportPath, ec) || ec) {
            spdlog::error("Duplicate report already exists or cannot be checked; refusing to overwrite: '{}'.",
                pathToUtf8(reportPath));
            return 1;
        }
    }
    DuplicateReportContext reportContext;
    reportContext.createdUtc = Jobs::NowUtc();
    *albumListPtr = catalogAlbums;
    for (const auto& library : catalogLibraries) {
        const auto scope = exclusions.find(library.libraryUid);
        reportContext.collections.push_back({
            databasePath, library.currentRoot, 0, 0, library.libraryUid,
            library.latestRunId, library.latestRunUtc, library.latestRunProfile, library.generation,
            scope == exclusions.end() ? SourceFolderScope::Folders{} : scope->second});
    }
    for (const auto& album : *albumListPtr) {
        for (const auto& track : album.trackList) {
            if (!track.catalogRecord || !track.catalogRecord->sampleRateHz ||
                !track.catalogRecord->channels) {
                spdlog::error("Duplicate catalog has no usable audio properties: '{}'.",
                    pathToUtf8(album.path.path() / track.trackPath));
                return 1;
            }
        }
        const auto collection = std::ranges::find(reportContext.collections, album.catalogLibraryId,
            &DuplicateReportContext::Collection::libraryUid);
        if (collection == reportContext.collections.end()) {
            spdlog::error("Duplicate catalog album has no selected stable library identity.");
            return 1;
        }
        ++collection->albums;
        collection->tracks += album.trackList.size();
        reportContext.albumCollections.emplace(pathToUtf8(album.path.path()),
            static_cast<std::size_t>(collection - reportContext.collections.begin()));
    }
    if (!albumCollection.ReassembleAlbums(albumListPtr)) {
        return 1;
    }
    const auto& albums = *albumListPtr;

    // Physical folder identity: the same folder loaded through overlapping libraries or repeated JSON
    // must never be reported as a duplicate of itself.
    std::vector<fs::path> albumKeys;
    std::vector<std::string> identityKeys;
    albumKeys.reserve(albums.size());
    identityKeys.reserve(albums.size());
    for (const auto& album : albums) {
        std::error_code ec;
        auto key = fs::weakly_canonical(album.path.path(), ec);
        if (ec) {
            if (review) {
                spdlog::error("Cannot resolve duplicate album '{}': {}",
                    pathToUtf8(album.path.path()), ec.message());
                return 1;
            }
            spdlog::warn("Cannot resolve duplicate album '{}' ({}); using its normalized path for identity.",
                pathToUtf8(album.path.path()), ec.message());
            std::error_code absoluteError;
            key = fs::absolute(album.path.path(), absoluteError).lexically_normal();
            if (absoluteError) key = album.path.path().lexically_normal();
        }
        identityKeys.push_back(duplicateIdentityKey(key));
        albumKeys.push_back(std::move(key));
    }
    if (!reportPath.empty()) {
        std::error_code ec;
        auto reportKey = fs::weakly_canonical(fs::absolute(reportPath, ec), ec);
        if (ec) {
            spdlog::error("Cannot resolve duplicate report path '{}': {}", pathToUtf8(reportPath), ec.message());
            return 1;
        }
        std::set<fs::path> sourceRoots;
        bool unknownSourceRoot = false;
        for (const auto& library : catalogLibraries) {
            std::error_code rootError;
            const auto root = fs::canonical(library.currentRoot, rootError);
            if (rootError || !fs::is_directory(root, rootError) || rootError) {
                spdlog::error("Cannot resolve source library root for duplicate report safety: '{}'.",
                    pathToUtf8(library.currentRoot));
                return 1;
            }
            sourceRoots.insert(root);
        }
        for (const auto& album : albums) {
            if (album.trackList.empty()) continue;
            for (const auto& track : album.trackList) {
                if (!track.libraryRoot || track.libraryRoot->empty()) {
                    unknownSourceRoot = true;
                    continue;
                }
                std::error_code rootError;
                const auto root = fs::canonical(*track.libraryRoot, rootError);
                if (rootError || !fs::is_directory(root, rootError) || rootError) {
                    spdlog::error("Cannot resolve source library root for duplicate report safety: '{}'.",
                        track.libraryRoot ? pathToUtf8(*track.libraryRoot) : "(missing)");
                    return 1;
                }
                sourceRoots.insert(root);
            }
        }
        if (unknownSourceRoot || sourceRoots.empty()) {
            spdlog::error("Cannot verify duplicate report is outside every source library because an input "
                "has no trusted library root; rescan the library to schema-v2 JSON.");
            return 1;
        }
        for (const auto& root : sourceRoots) {
            if (DuplicateReview::IsSameOrChildPath(reportKey, root)) {
                spdlog::error("Duplicate report must be outside every scanned source library: '{}'.",
                    pathToUtf8(reportPath));
                return 1;
            }
        }
        for (const auto& key : albumKeys) {
            if (DuplicateReview::IsSameOrChildPath(reportKey, key)) {
                spdlog::error("Duplicate report must not be written inside a scanned album folder: '{}'.",
                    pathToUtf8(reportPath));
                return 1;
            }
        }
    }

    const auto settings = AppSettingsJson::AppSetting();
    const auto matchOptions = effectiveDuplicateOptions();
    reportContext.matching = matchOptions;

    spdlog::info("Finding duplicated albums...");
    std::unique_ptr<RunLogging::PhaseProgress> matchingProgress;
    auto currentMatchingPhase = DuplicateMatcher::ProgressPhase::Indexing;
    std::size_t lastMatchingCount = 0;
    const auto matches = DuplicateMatcher::FindDuplicates(albums, identityKeys, matchOptions,
        [&](DuplicateMatcher::ProgressPhase phase, std::size_t completed, std::optional<std::size_t> total) {
            if (!matchingProgress || phase != currentMatchingPhase) {
                if (matchingProgress) matchingProgress->Finish();
                currentMatchingPhase = phase;
                lastMatchingCount = 0;
                const auto key = phase == DuplicateMatcher::ProgressPhase::Indexing ? "duplicates.indexing" :
                    phase == DuplicateMatcher::ProgressPhase::Candidates ? "duplicates.candidates" : "duplicates.matching";
                const auto label = phase == DuplicateMatcher::ProgressPhase::Indexing ? "Indexing albums" :
                    phase == DuplicateMatcher::ProgressPhase::Candidates ? "Building candidate pairs" : "Comparing candidates";
                matchingProgress = std::make_unique<RunLogging::PhaseProgress>(label, total,
                    phase == DuplicateMatcher::ProgressPhase::Indexing ? "albums" : "pairs", "", key);
            }
            matchingProgress->Advance(completed - lastMatchingCount);
            lastMatchingCount = completed;
        });
    if (matchingProgress) matchingProgress->Finish();
    std::vector<std::vector<std::size_t>> selectedAlbumsByGroup(matches.groups.size());
    if (quarantinePaths) {
        if (!review) {
            spdlog::error("Duplicate quarantine decisions require a review context.");
            return 1;
        }
        std::set<std::string> selectedKeys;
        for (const auto& requestedPath : *quarantinePaths) {
            std::error_code ec;
            const auto canonical = fs::canonical(requestedPath, ec);
            if (ec) {
                spdlog::error("Cannot resolve selected duplicate album '{}': {}",
                    pathToUtf8(requestedPath), ec.message());
                return 1;
            }
            const auto key = duplicateIdentityKey(canonical);
            if (!selectedKeys.insert(key).second) {
                spdlog::error("Duplicate quarantine selection contains the same album more than once: '{}'.",
                    pathToUtf8(requestedPath));
                return 1;
            }
            std::vector<std::pair<std::size_t, std::size_t>> candidates;
            for (std::size_t groupIndex = 0; groupIndex < matches.groups.size(); ++groupIndex) {
                for (const auto albumIndex : matches.groups[groupIndex].albums) {
                    if (identityKeys[albumIndex] == key) {
                        candidates.emplace_back(groupIndex, albumIndex);
                    }
                }
            }
            if (candidates.size() != 1) {
                spdlog::error("Selected album is not in exactly one current duplicate group: '{}'.",
                    pathToUtf8(requestedPath));
                return 1;
            }
            selectedAlbumsByGroup[candidates.front().first].push_back(candidates.front().second);
        }
        for (auto first = selectedKeys.begin(); first != selectedKeys.end(); ++first) {
            for (auto second = std::next(first); second != selectedKeys.end(); ++second) {
                const auto firstPath = CommonUtils::path_from_utf8(*first);
                const auto secondPath = CommonUtils::path_from_utf8(*second);
                if (DuplicateReview::IsSameOrChildPath(firstPath, secondPath) ||
                    DuplicateReview::IsSameOrChildPath(secondPath, firstPath)) {
                    spdlog::error("Duplicate quarantine selections cannot contain nested album folders.");
                    return 1;
                }
            }
        }
        // Checked for every group before any album is copied or moved.
        for (std::size_t groupIndex = 0; groupIndex < matches.groups.size(); ++groupIndex) {
            const auto& group = matches.groups[groupIndex];
            if (!selectedAlbumsByGroup[groupIndex].empty() &&
                selectedAlbumsByGroup[groupIndex].size() >= group.albums.size()) {
                RunLogging::ReportDiagnostic({ "duplicate-selection-invalid",
                    "Every album of a duplicate group was selected; at least one album must remain.",
                    pathToUtf8(albums[group.albums.front()].path.path()),
                    { "Clear the selection of at least one album in this group and try again.",
                      "Nothing was copied, moved or removed for this request." }, false });
                return 1;
            }
        }
    }
    const auto& stats = matches.statistics;
    for (const auto& alias : matches.aliases) {
        if (alias.contentDiffers) {
            spdlog::warn("Album folder loaded more than once with different catalog contents; compared once "
                "(rescan with option 2 to refresh): '{}'.", pathToUtf8(albums[alias.excluded].path.path()));
        }
        else {
            spdlog::warn("Album folder loaded more than once (overlapping libraries or JSON); compared once: '{}'.",
                pathToUtf8(albums[alias.excluded].path.path()));
        }
    }
    if (stats.skippedMd5Buckets) {
        spdlog::warn("{} FLAC MD5 value(s) shared by more than {} albums were not used to propose candidates.",
            stats.skippedMd5Buckets, matchOptions.maxMd5BucketAlbums);
    }
    spdlog::info("Duplicate coverage: {} album(s) loaded, {} alias(es) excluded, {} empty excluded, "
        "{} considered, {} candidate pair(s) evaluated.",
        stats.loaded, stats.aliasesExcluded, stats.emptyExcluded, stats.considered, stats.candidatePairs);
    spdlog::info("Found {} duplicate album pair(s) in {} group(s) (exact {}, strong {}, probable {}, partial {}).",
        stats.reportedPairs, stats.groups, stats.exact, stats.strong, stats.probable, stats.partial);

    const auto trackOrder = [](const MediaTrack* left, const MediaTrack* right) {
        const auto leftDuration = left->formatInfo.format.duration.value_or(-1);
        const auto rightDuration = right->formatInfo.format.duration.value_or(-1);
        if (leftDuration != rightDuration) return leftDuration < rightDuration;
        const auto title = [](const MediaTrack* track) {
            if (!track->formatInfo.format.tags) return std::string{};
            const auto& tags = *track->formatInfo.format.tags;
            const auto found = tags.find("title");
            return found == tags.end() ? std::string{} : found->second;
        };
        const auto leftTitle = title(left);
        const auto rightTitle = title(right);
        if (leftTitle != rightTitle) return leftTitle < rightTitle;
        return left->trackPath < right->trackPath;
    };
    using ProbedAlbum = DuplicateComparison::AlbumSnapshot;
    // Re-reads the current files once per album so reports reflect the disk, not only the catalog.
    const auto reProbe = [&](const MediaAlbum& album) {
        ProbedAlbum probed;
        std::set<fs::path> scannedNames;
        for (const auto& track : album.trackList) {
            if (track.trackPath.empty() || track.trackPath.has_root_path() ||
                track.trackPath.has_parent_path() || track.trackPath == "." ||
                track.trackPath == ".." || !scannedNames.insert(track.trackPath).second) {
                throw std::runtime_error("Invalid or repeated track path in duplicate catalog.");
            }
        }
        for (const auto& current : fs::directory_iterator(album.path.path())) {
            if (MediaTrack::IsValidMedia(current)) {
                ++probed.currentCount;
                if (!scannedNames.contains(current.path().filename())) {
                    probed.addedTracks.push_back(current.path().filename());
                    spdlog::warn("Track added since scan; not compared: '{}'.", pathToUtf8(current.path()));
                }
            }
            else probed.otherEntries.push_back(current.path().filename());
        }
        const auto& tracks = album.trackList;
        std::vector<std::size_t> probeIndices;
        std::vector<std::uintmax_t> sizes(tracks.size());
        probed.tracks.resize(tracks.size());
        for (std::size_t i = 0; i < tracks.size(); ++i) {
            const auto path = album.path.path() / tracks[i].trackPath;
            std::error_code ec;
            const auto status = fs::status(path, ec);
            if (ec == std::errc::no_such_file_or_directory || (!ec && !fs::exists(status))) {
                spdlog::warn("Scanned track is missing: '{}'.", pathToUtf8(path));
                continue;
            }
            if (ec || !fs::is_regular_file(status)) {
                throw std::runtime_error("Cannot access scanned track '" + pathToUtf8(path) +
                    "': " + (ec ? ec.message() : "not a regular file"));
            }
            sizes[i] = fs::file_size(path);
            if (tracks[i].catalogRecord) {
                const auto modified = CommonUtils::fileModificationTimeUtc(path);
                const auto& record = *tracks[i].catalogRecord;
                if (sizes[i] != record.sizeBytes ||
                    (modified && record.modifiedUtc && modified != record.modifiedUtc)) {
                    probed.changedTracks.push_back(i);
                    spdlog::warn("Scanned track changed since scan: '{}'; results use current metadata.",
                        pathToUtf8(path));
                }
            }
            probeIndices.push_back(i);
        }
        // Bounded like scan metadata reads: one thread per track exhausts resources on large albums.
        const unsigned int hardwareConcurrency = std::thread::hardware_concurrency();
        const std::size_t probeWorkers = settings->MetadataScanMaxThreads > 0
            ? static_cast<std::size_t>(settings->MetadataScanMaxThreads)
            : (hardwareConcurrency == 0 ? 4 : hardwareConcurrency);
        std::vector<MetadataReadResult> results(probeIndices.size());
        BoundedTaskRunner::ForEach(probeIndices.size(), probeWorkers, [&](std::size_t index) {
            results[index] = MediaTrack::ReadMetadataInfoFromFile(
                album.path.path() / tracks[probeIndices[index]].trackPath);
        });
        for (std::size_t index = 0; index < probeIndices.size(); ++index) {
            const auto i = probeIndices[index];
            auto& result = results[index];
            if (result.error || !std::ranges::any_of(result.mediaInfo.streams,
                [](const Stream& stream) { return stream.codec_type == "audio"; })) {
                throw std::runtime_error("Duplicate comparison could not read '" +
                    pathToUtf8(album.path.path() / tracks[i].trackPath) + "': " +
                    result.error.value_or("No audio stream found."));
            }
            probed.tracks[i] = MediaTrack{ tracks[i].trackPath, sizes[i], std::move(result.mediaInfo) };
        }
        if (!reportPath.empty()) {
            std::vector<fs::path> nestedPaths;
            for (const auto& entry : fs::recursive_directory_iterator(album.path.path())) {
                const auto status = entry.symlink_status();
                const bool regular = fs::is_regular_file(status);
                const auto relative = entry.path().lexically_relative(album.path.path());
                const bool audio = regular && MediaTrack::IsFileAcceptedAudioFile(entry.path());
                std::optional<std::string> hash;
                if (regular && !audio) {
                    hash = DecodeAnalyzer::FileSha256(entry.path());
                    if (!hash) throw std::runtime_error("Cannot hash album companion: " + pathToUtf8(entry.path()));
                }
                probed.entries.push_back({ relative,
                    fs::is_symlink(status) ? "link" : fs::is_directory(status) ? "directory" :
                        regular ? "file" : "other",
                    regular ? std::optional<std::uintmax_t>{ entry.file_size() } : std::nullopt,
                    regular ? CommonUtils::fileModificationTimeUtc(entry.path()) : std::nullopt, hash });
                if (audio && relative.has_parent_path()) nestedPaths.push_back(relative);
            }
            std::ranges::sort(probed.entries, {}, &DuplicateComparison::FolderEntry::name);
            std::ranges::sort(nestedPaths);
            probed.nestedTracks.resize(nestedPaths.size());
            BoundedTaskRunner::ForEach(nestedPaths.size(), probeWorkers, [&](std::size_t index) {
                const auto path = album.path.path() / nestedPaths[index];
                auto result = MediaTrack::ReadMetadataInfoFromFile(path);
                if (result.error || !std::ranges::any_of(result.mediaInfo.streams,
                    [](const Stream& stream) {
                        return stream.codec_type == "audio" && stream.channels.value_or(0) > 0;
                    })) {
                    throw std::runtime_error("Cannot inspect nested album track '" + pathToUtf8(path) +
                        "': " + result.error.value_or("No usable audio stream metadata found."));
                }
                probed.nestedTracks[index] = MediaTrack{
                    nestedPaths[index], fs::file_size(path), std::move(result.mediaInfo) };
            });
            probed.recursive = true;
        }
        return probed;
    };

    std::map<std::size_t, std::string> reportAlbumDetails;
    const auto processGroups = [&]() -> int {
        RunLogging::PhaseProgress comparison("Checking current duplicate tracks", matches.pairs.size(),
            "pairs processed", "", "duplicates.comparison");
        std::vector<bool> quarantinedAlbums(albums.size(), false);
        std::size_t pairNumber = 0;
        const bool useColor = PlatformUtils::EnableConsoleColors();
        for (std::size_t groupIndex = 0; groupIndex < matches.groups.size(); ++groupIndex) {
            const auto& group = matches.groups[groupIndex];
            try {
                std::vector<std::size_t> remaining;
                std::map<std::size_t, std::size_t> positionByAlbum;
                for (const auto album : group.albums) {
                    if (!quarantinedAlbums[album]) {
                        positionByAlbum.emplace(album, remaining.size());
                        remaining.push_back(album);
                    }
                }
                std::map<std::size_t, ProbedAlbum> probes;
                const auto probe = [&](std::size_t index) -> const ProbedAlbum& {
                    comparison.SetItem({ pathToUtf8(albums[index].path.path()), "Re-probing album tracks",
                        std::nullopt, std::nullopt, std::nullopt });
                    auto found = probes.find(index);
                    if (found == probes.end()) {
                        found = probes.emplace(index, reProbe(albums[index])).first;
                        if (!reportPath.empty()) {
                            reportAlbumDetails.emplace(index,
                                DuplicateComparison::AlbumDetailsJson(albums[index], found->second));
                        }
                    }
                    return found->second;
                };
                for (const auto pairIndex : group.pairs) {
                    ++pairNumber;
                    const auto& pair = matches.pairs[pairIndex];
                    const auto& evaluation = pair.evaluation;
                    if (quarantinedAlbums[pair.first] || quarantinedAlbums[pair.second]) {
                        spdlog::info("Skipping duplicate pair {}/{} because an album was copied to quarantine.",
                            pairNumber, matches.pairs.size());
                        if (summary) ++summary->skippedDuplicatePairs;
                        comparison.Advance();
                        continue;
                    }
                    const auto& album1 = albums[pair.first];
                    const auto& album2 = albums[pair.second];
                    const auto& dir1 = album1.path.path();
                    const auto& dir2 = album2.path.path();
                    std::string evidence;
                    for (const auto& item : evaluation.evidence) {
                        evidence += (evidence.empty() ? "" : "; ") + item;
                    }
                    std::string confidenceLabel = DuplicateMatcher::ConfidenceName(evaluation.confidence);
                    std::ranges::transform(confidenceLabel, confidenceLabel.begin(),
                        [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
                    spdlog::info("Duplicate candidate [{}/{}] CONFIDENCE {} (scan-time): {}", pairNumber,
                        matches.pairs.size(), confidenceLabel, evidence);
                    const auto& probe1 = probe(pair.first);
                    const auto& probe2 = probe(pair.second);
                    if (probe1.currentCount != probe2.currentCount) {
                        spdlog::warn("Album track count differs: {} vs {}", probe1.currentCount, probe2.currentCount);
                    }
                    auto trackPairs = evaluation.trackPairs;
                    std::ranges::sort(trackPairs, [&](const auto& left, const auto& right) {
                        return trackOrder(&album1.trackList[left.first], &album1.trackList[right.first]);
                    });
                    auto displayEvaluation = evaluation;
                    displayEvaluation.trackPairs = trackPairs;
                    spdlog::info("{}", DuplicateComparison::DescribePair(positionByAlbum.at(pair.first) + 1,
                        positionByAlbum.at(pair.second) + 1, album1, probe1, album2, probe2,
                        displayEvaluation, matchOptions, true, useColor));
                    spdlog::info("Potentially duplicated albums [{}/{}]:\n\tAlbum [{}]: \"{}\"\n\tAlbum [{}]: \"{}\"",
                        pairNumber, matches.pairs.size(), positionByAlbum.at(pair.first) + 1, pathToUtf8(dir1),
                        positionByAlbum.at(pair.second) + 1, pathToUtf8(dir2));
                    if (summary) ++summary->completed;
                    comparison.Advance();
                }

                if (remaining.size() > 1) {
                    spdlog::info("\n=== Duplicate group review summary (album numbers match the menu) ===");
                    for (const auto album : remaining) {
                        spdlog::info("{}", DuplicateComparison::DescribeAlbum(
                            positionByAlbum.at(album) + 1, albums[album], probe(album)));
                    }
                    for (const auto pairIndex : group.pairs) {
                        const auto& pair = matches.pairs[pairIndex];
                        if (quarantinedAlbums[pair.first] || quarantinedAlbums[pair.second]) continue;
                        spdlog::info("{}", DuplicateComparison::DescribePair(positionByAlbum.at(pair.first) + 1,
                            positionByAlbum.at(pair.second) + 1, albums[pair.first], probe(pair.first),
                            albums[pair.second], probe(pair.second), pair.evaluation, matchOptions, false, useColor));
                    }
                    spdlog::info("Decision notes: only listed pairs are direct matches; a connected group does not "
                        "mean every album matches every other album.\n"
                        "Current properties/tags are re-probed; hashes, artwork inventory and integrity results "
                        "are scan-only. Size/time checks cannot prove unchanged audio; legacy scans lack these checks.\n"
                        "Higher bitrate, sample rate, bit depth or larger files do not establish better source quality. "
                        "Lossless format does not prove a lossless original. No listening/signal-quality analysis "
                        "or fresh decoded-audio hash verification was performed.\n"
                        "Non-audio companion files and subfolders are not compared; whole-folder copies include them.\n"
                        "Missing/unknown data is not evidence of equality. Review edition tags, bonus/missing tracks "
                        "and warnings before choosing an album; no automatic keep/delete recommendation is made.");
                }
                if (!review) {
                    if (openDuplicateFolders) {
                        for (const auto album : remaining) PlatformUtils::OpenDirectory(albums[album].path.path());
                    }
                    continue;
                }
                if (remaining.size() < 2) continue;
                std::vector<fs::path> paths;
                for (const auto album : remaining) paths.push_back(albums[album].path.path());
                std::vector<std::pair<std::size_t, std::size_t>> directMatches;
                for (const auto pairIndex : group.pairs) {
                    const auto& pair = matches.pairs[pairIndex];
                    const auto first = positionByAlbum.find(pair.first);
                    const auto second = positionByAlbum.find(pair.second);
                    if (first != positionByAlbum.end() && second != positionByAlbum.end()) {
                        directMatches.emplace_back(first->second, second->second);
                    }
                }
                if (directMatches.empty()) {
                    spdlog::warn("Duplicate group has no direct match among its remaining albums; review skipped.");
                    continue;
                }
                const auto validateEvidence = [&](const std::vector<bool>& copied) {
                    const auto refuse = [](const fs::path& path) {
                        throw std::runtime_error("Duplicate evidence changed at '" + pathToUtf8(path) +
                            "'. Recatalog and match again before copying.");
                    };
                    std::vector<DuplicateMatcher::AlbumProfile> fresh(paths.size());
                    for (std::size_t index = 0; index < paths.size(); ++index) {
                        if (copied[index]) continue;
                        const auto& path = paths[index];
                        const auto& catalog = albums[remaining[index]];
                        if (PlatformUtils::IsLinkOrReparsePoint(path) ||
                            duplicateIdentityKey(fs::canonical(path)) != identityKeys[remaining[index]]) {
                            refuse(path);
                        }
                        std::set<fs::path> audioPaths;
                        for (const auto& entry : fs::directory_iterator(path)) {
                            if (PlatformUtils::IsLinkOrReparsePoint(entry.path())) refuse(entry.path());
                            if (entry.is_regular_file() && MediaTrack::IsFileAcceptedAudioFile(entry.path())) {
                                audioPaths.insert(entry.path().filename());
                            }
                        }
                        if (audioPaths.size() != catalog.trackList.size()) refuse(path);
                        auto current = catalog;
                        for (auto& track : current.trackList) {
                            const auto file = path / track.trackPath;
                            if (!audioPaths.erase(track.trackPath) || !track.catalogRecord) refuse(file);
                            const auto& previous = *track.catalogRecord;
                            const auto unchanged = [&] {
                                return !PlatformUtils::IsLinkOrReparsePoint(file) &&
                                    fs::is_regular_file(file) && fs::file_size(file) == previous.sizeBytes &&
                                    previous.modifiedUtc && CommonUtils::fileModificationTimeUtc(file) == previous.modifiedUtc;
                            };
                            if (!unchanged()) refuse(file);
                            auto scanned = TagLibReader::Read(file, previous.relativePath);
                            if (!scanned.record || scanned.error || scanned.record->error) refuse(file);
                            if (previous.decodeSupport == "verified" && previous.integrity.pcmSha256) {
                                DecodeAnalyzer::Analyze(file, *scanned.record, false);
                                if (scanned.record->decodeSupport != "verified" ||
                                    scanned.record->integrity.pcmSha256 != previous.integrity.pcmSha256) refuse(file);
                            }
                            if (previous.decodeSupport == "failed") refuse(file);
                            if (!unchanged()) refuse(file);
                            track.catalogRecord = std::move(scanned.record);
                        }
                        fresh[index] = DuplicateMatcher::BuildProfile(current, matchOptions);
                        if (fresh[index] != DuplicateMatcher::BuildProfile(catalog, matchOptions)) refuse(path);
                    }
                    for (const auto& [first, second] : directMatches) {
                        if (!copied[first] && !copied[second] &&
                            !DuplicateMatcher::EvaluatePair(fresh[first], fresh[second], matchOptions).duplicate) {
                            refuse(paths[first]);
                        }
                    }
                };
                const auto runConfirmedCopy = [&](const std::vector<bool>& copied, const std::function<void()>& copy) {
                    const auto storageKind = settings->CatalogStorageKind;
                    std::vector<CatalogLibraryInfo> current;
                    if (!CatalogDatabase::ListLibraries(databasePath, current, storageKind)) {
                        throw std::runtime_error("Cannot verify catalog source roots before duplicate copy.");
                    }
                    const auto state = fs::weakly_canonical(Jobs::StateDirectory() / "jobs");
                    const auto reservationPath = fs::weakly_canonical(state / "catalog-reservations.lock");
                    const auto unsafeState = [&](const fs::path& root) {
                        const auto key = fs::weakly_canonical(root);
                        return isSameOrChildPath(state, key) || isSameOrChildPath(reservationPath, key);
                    };
                    if (std::ranges::any_of(current, [&](const auto& library) {
                            return unsafeState(library.currentRoot);
                        }) || std::ranges::any_of(settings->MediaDirectoryList, [&](const auto& library) {
                            return !library.mediaPath.empty() && unsafeState(pathFromUtf8(library.mediaPath));
                        })) {
                        throw std::runtime_error("The catalog reservation registry overlaps a source library.");
                    }
                    const auto dbKey = normalizedCatalogPath(databasePath);
                    std::vector<Jobs::CatalogReservationTarget> targets;
                    for (const auto& library : catalogLibraries) {
                        const auto key = sha256Text(dbKey + '\n' + library.libraryUid);
                        if (!key) throw std::runtime_error("Cannot identify the catalog reservation for duplicate copy.");
                        targets.push_back({*key, library.currentRoot});
                    }
                    Jobs::WithCatalogCopyLease(targets, [&] {
                        if (!CatalogDatabase::ListLibraries(databasePath, current, storageKind)) {
                            throw std::runtime_error("Cannot verify the catalog snapshot before duplicate copy.");
                        }
                        for (const auto& selected : catalogLibraries) {
                            if (std::ranges::none_of(current, [&](const CatalogLibraryInfo& library) {
                                return library.libraryUid == selected.libraryUid &&
                                    library.lifecycleState == "active" &&
                                    library.generation == selected.generation &&
                                    library.currentRoot == selected.currentRoot;
                            })) {
                                throw std::runtime_error("The selected catalog changed. Match again before copying.");
                            }
                        }
                        validateEvidence(copied);
                        copy();
                    });
                };
                DuplicateReview::GroupResult decision;
                if (quarantinePaths) {
                    std::vector<std::size_t> selectedPositions;
                    for (const auto album : selectedAlbumsByGroup[groupIndex]) {
                        const auto found = positionByAlbum.find(album);
                        if (found == positionByAlbum.end()) {
                            spdlog::error("Selected duplicate album was already quarantined by another review group.");
                            return 1;
                        }
                        selectedPositions.push_back(found->second);
                    }
                    std::vector<bool> simulatedQuarantined(paths.size(), false);
                    for (const auto source : selectedPositions) {
                        const auto remainingCount = paths.size() -
                            static_cast<std::size_t>(std::ranges::count(simulatedQuarantined, true));
                        if (remainingCount <= 1 || simulatedQuarantined[source]) {
                            RunLogging::ReportDiagnostic({ "duplicate-selection-invalid",
                                "Every album of a duplicate group was selected; at least one album must remain.",
                                pathToUtf8(paths.front()),
                                { "Clear the selection of at least one album in this group and try again.",
                                  "Nothing was copied or removed for this request." }, false });
                            return 1;
                        }
                        if (remainingCount > 2) {
                            std::size_t firstRemaining = paths.size();
                            for (std::size_t index = 0; index < paths.size(); ++index) {
                                if (index != source && !simulatedQuarantined[index]) {
                                    firstRemaining = index;
                                    break;
                                }
                            }
                            std::vector<bool> reachable(paths.size(), false);
                            std::vector<std::size_t> pending{ firstRemaining };
                            reachable[firstRemaining] = true;
                            while (!pending.empty()) {
                                const auto current = pending.back();
                                pending.pop_back();
                                for (const auto& [first, second] : directMatches) {
                                    const auto next = first == current ? second :
                                        second == current ? first : paths.size();
                                    if (next < paths.size() && next != source && !simulatedQuarantined[next] &&
                                        !reachable[next]) {
                                        reachable[next] = true;
                                        pending.push_back(next);
                                    }
                                }
                            }
                            const auto connectedCount =
                                static_cast<std::size_t>(std::ranges::count(reachable, true));
                            if (connectedCount != remainingCount - 1) {
                                spdlog::error("Selected album would disconnect the remaining direct-match group.");
                                return 1;
                            }
                        }
                        simulatedQuarantined[source] = true;
                    }
                    std::ostringstream scripted;
                    for (const auto selected : selectedPositions) {
                        scripted << selected + 1 << "\nCOPY\n";
                    }
                    scripted << '\n';
                    std::istringstream scriptedInput(scripted.str());
                    std::ostringstream scriptedOutput;
                    decision = DuplicateReview::ReviewGroup(paths, directMatches, review->libraryRoots,
                        review->outputRoot, false, scriptedInput, scriptedOutput, runConfirmedCopy);
                    std::cout << scriptedOutput.str();
                    if (decision.action != DuplicateReview::Action::Continue ||
                        decision.copiedAlbums.size() != selectedPositions.size()) {
                        spdlog::error("Duplicate review did not apply every selected quarantine copy.");
                        return 1;
                    }
                }
                else {
                    decision = DuplicateReview::ReviewGroup(paths, directMatches,
                        review->libraryRoots, review->outputRoot, openDuplicateFolders, std::cin, std::cout,
                        runConfirmedCopy);
                }
                for (std::size_t i = 0; i < decision.copiedAlbums.size(); ++i) {
                    const auto& copiedKey = albumKeys[remaining[decision.copiedAlbums[i]]];
                    for (std::size_t album = 0; album < albumKeys.size(); ++album) {
                        if (DuplicateReview::IsSameOrChildPath(albumKeys[album], copiedKey)) quarantinedAlbums[album] = true;
                    }
                    if (summary) {
                        ++summary->quarantinedAlbums;
                        summary->outputs.push_back(decision.destinations[i]);
                    }
                }
                if (decision.action == DuplicateReview::Action::Error) return 1;
                if (decision.action == DuplicateReview::Action::Stop) {
                    if (summary) summary->reviewStopped = true;
                    spdlog::info("Duplicate review stopped by user; remaining groups were not processed.");
                    return 2;
                }
            }
            catch (const fs::filesystem_error& e) {
                spdlog::error("Error getting track information: {}", e.what());
                return 1;
            }
            catch (const std::exception& e) {
                spdlog::error("Error processing duplicate group: {}", e.what());
                return 1;
            }
        }
        comparison.Finish();
        return 0;
    };

    const auto outcome = processGroups();
    RunLogging::PhaseProgress reportProgress("Publishing duplicate report", std::nullopt,
        "report", "", "duplicates.report");
    if (!reportPath.empty()) {
        const char* status = outcome == 0 ? "completed" : outcome == 2 ? "stopped" : "failed";
        if (!writeDuplicateReport(reportPath, status, albums, matches, reportAlbumDetails, reportContext)) return 1;
    }
    reportProgress.Finish(outcome == 0);
    return outcome == 1 ? 1 : 0;
}

int ExportJSONToDB(const std::vector<MediaDirectoryElement>& mediaDirectoryList,
    ManualOperationSummary& summary, bool requireConfirmation = true)
{
    summary.unit = "JSON batches imported";
    auto appSettingPtr = AppSettingsJson::AppSetting();

    AlbumCollection albumCollection;
    const auto databasePath = absoluteDisplayPath(sharedCatalogDatabasePath(*appSettingPtr));

    struct ImportPlan {
        CatalogLibraryOptions library;
        fs::path root;
        std::vector<fs::path> json;
    };
    std::vector<ImportPlan> plans;
    for (const auto& mediaEntry : mediaDirectoryList) {
        auto normalizedEntry = mediaEntry;
        if (!normalizedEntry.mediaName || normalizedEntry.mediaName->empty()) {
            normalizedEntry.mediaName = directoryNameUtf8(pathFromUtf8(normalizedEntry.mediaPath));
        }
        const auto name = pathFromUtf8(normalizedEntry.mediaName.value_or(""));
        if (name == "." || name == ".." || name.has_root_path() || name.has_parent_path()) {
            spdlog::error("Library name must be a single directory name for database import.");
            return 1;
        }
        const auto libraryRoot = pathFromUtf8(mediaEntry.mediaPath);
        ImportPlan plan{
            { normalizedEntry.libraryId,
                normalizedEntry.outputName(), libraryRoot, appSettingPtr->ScanTier, "full",
                appSettingPtr->CatalogStorageKind },
            libraryRoot,
            {}
        };
        for (const auto& json : findJsonFiles(configuredCatalogDirectory(
            pathFromUtf8(appSettingPtr->OutDirectory), name))) {
            plan.json.push_back(absoluteDisplayPath(json));
        }
        std::error_code ec;
        const bool exists = fs::exists(databasePath, ec);
        if (ec || (exists && !fs::is_regular_file(databasePath, ec)) || ec) {
            spdlog::error("Cannot use database output: '{}'.", pathToUtf8(databasePath));
            return 1;
        }
        std::cout << "\nOperation preview: publish library catalog\n"
            << "  Source library: " << pathToUtf8(libraryRoot) << '\n'
            << "  JSON input files: " << plan.json.size() << '\n';
        for (const auto& json : plan.json) {
            std::cout << "    Input: " << pathToUtf8(json) << '\n';
        }
        std::cout << "  SQLite catalog: " << pathToUtf8(databasePath)
            << "\n  Database: " << (exists ? "existing records will be updated" : "new file")
            << "\n  Overwrite: current records for this library are reconciled transactionally; "
            "other libraries remain unchanged.\n";
        if (plan.json.empty()) {
            spdlog::error("No generated JSON input for this library; run option 2 first.");
            return 1;
        }
        plans.push_back(std::move(plan));
    }
    if (plans.empty()) {
        spdlog::error("No active libraries configured for database import.");
        return 1;
    }
    summary.outputs.push_back(databasePath);
    if (requireConfirmation) {
        const auto confirmation = ConfirmPreview();
        if (confirmation != MenuConfirmation::Run) {
            return cancelledMenuResult(confirmation);
        }
    }
    summary.Start();
    std::vector<std::shared_ptr<DirectoryContentEntryList>> albumsByPlan;
    std::vector<CatalogRemovalPreview> removalPreviews;
    std::vector<bool> allowMassRemovals;
    albumsByPlan.reserve(plans.size());
    removalPreviews.reserve(plans.size());
    allowMassRemovals.reserve(plans.size());
    for (const auto& plan : plans) {
        auto albums = std::make_shared<DirectoryContentEntryList>();
        for (const auto& json : plan.json) {
            spdlog::info("Processing: {}", pathToUtf8(json));
            const auto part = albumCollection.LoadAlbumsFromJSON(json);
            if (!part) {
                spdlog::error("Failed to read JSON: '{}'.", pathToUtf8(json));
                return 1;
            }
            albums->insert(albums->end(), part->begin(), part->end());
        }
        if (!validateScanManifest(plan.json.front().parent_path(), plan.json, albums.get(), nullptr, true)) {
            return 1;
        }
        if (!albumCollection.ReassembleAlbums(albums)) {
            return 1;
        }
        albumCollection.SortAlbums(albums, { { SortBy::AlbumName, true } });
        CatalogRemovalPreview preview;
        if (!CatalogDatabase::PreviewReconciliation(*albums, plan.library, databasePath, preview)) {
            return 1;
        }
        removalPreviews.push_back(preview);
        albumsByPlan.push_back(std::move(albums));
    }
    for (std::size_t index = 0; index < plans.size(); ++index) {
        const auto& preview = removalPreviews[index];
        std::cout << "\nCatalog reconciliation preview for '" << plans[index].library.name << "': "
            << preview.filesToRemove << " of " << preview.presentFiles
            << " currently present files would be removed.\n";
        if (!preview.RequiresMassRemovalApproval()) {
            allowMassRemovals.push_back(false);
            continue;
        }
        std::cout << "This exceeds the automatic safety threshold (>20% or >500 files).\n";
        const auto confirmation = ConfirmRemovalApproval();
        if (confirmation != MenuConfirmation::Run) {
            summary.reviewStopped = true;
            summary.outputDescription =
                "Catalog publication canceled; shared catalog rows remain unchanged.";
            return cancelledMenuResult(confirmation);
        }
        allowMassRemovals.push_back(true);
    }
    for (std::size_t index = 0; index < plans.size(); ++index) {
        if (!albumCollection.ExportToDatabase(
                albumsByPlan[index], plans[index].library, databasePath, allowMassRemovals[index])) {
            return 1;
        }
        summary.completed += plans[index].json.size();
    }

    return 0;
}

static int runCatalog(const CommandLineOptions& request,
    const fs::path& outputRoot,
    const std::function<bool(Jobs::JobBinding&, const CommandLineOptions&)>& bindJob,
    ManualOperationSummary* summary = nullptr)
{
    const auto settings = AppSettingsJson::AppSetting();
    const bool replacingCatalogs = !request.replacementCatalogs.empty();
    const auto selectors = request.catalogLibraries.empty()
        ? std::vector<std::string>{request.inputPath} : request.catalogLibraries;
    const auto overlaps = [](const fs::path& a, const fs::path& b) {
        return isSameOrChildPath(a, b) || isSameOrChildPath(b, a);
    };
    const auto discoveryFailure = [&](const fs::path& source, const std::string& message) {
        spdlog::error("Catalog discovery failed: {}", message);
        ScanReport report;
        report.runId = std::to_string(std::chrono::system_clock::now().time_since_epoch().count());
        report.status = "failed";
        report.scanTier = request.scanTierSpecified ? request.scanTier : "catalog";
        report.sourceRoot = pathToUtf8(source);
        report.outputDirectory = pathToUtf8(outputRoot);
        report.sqliteCommitted = false;
        report.diagnostics.push_back({std::nullopt, std::nullopt,
            {"preflight", "filesystem", DiagnosticCode::ScanPreflightFailed, DiagnosticSeverity::Error, message},
            pathToUtf8(source)});
        auto roots = settings->MediaDirectoryList;
        MediaDirectoryElement selected{};
        selected.mediaPath = pathToUtf8(source);
        roots.push_back(std::move(selected));
        writeFallbackScanReport(report, roots);
        return 1;
    };
    struct Plan {
        MediaDirectoryElement library;
        std::string selector;
        fs::path source;
        fs::path sourceKey;
        std::string displayName;
        Jobs::JobBinding job;
        std::uint64_t generation{ 0 };
        PreparedCatalogDiscovery discovery;
    };
    std::vector<Plan> plans;
    for (const auto& selector : selectors) {
        const auto configuredById = std::ranges::find(settings->MediaDirectoryList, selector,
            &MediaDirectoryElement::libraryId);
        auto configured = configuredById;
        const auto& input = configured == settings->MediaDirectoryList.end() ? selector : configured->mediaPath;
        if (input.empty()) {
            spdlog::error("Catalog library selector does not identify a source directory.");
            return 1;
        }
        const auto source = absoluteDisplayPath(pathFromUtf8(input));
        const auto sourceKey = fs::weakly_canonical(source);
        if (!fs::is_directory(sourceKey) || PlatformUtils::IsLinkOrReparsePoint(source)) {
            return discoveryFailure(source, "Catalog source must be a readable directory and not a link: '" +
                pathToUtf8(source) + "'.");
        }
        if (std::ranges::any_of(plans, [&](const auto& plan) { return overlaps(sourceKey, plan.sourceKey); })) {
            spdlog::error("Selected catalog sources overlap or are repeated: '{}'.", pathToUtf8(source));
            return 1;
        }
        if (configured == settings->MediaDirectoryList.end()) {
            configured = std::ranges::find_if(settings->MediaDirectoryList, [&](const auto& entry) {
                if (entry.mediaPath.empty()) return false;
                const auto root = fs::weakly_canonical(pathFromUtf8(entry.mediaPath));
                return isSameOrChildPath(root, sourceKey) && isSameOrChildPath(sourceKey, root);
            });
        }
        MediaDirectoryElement library{};
        if (configured != settings->MediaDirectoryList.end()) library = *configured;
        else {
            const auto digest = sha256Text(normalizedCatalogPath(sourceKey));
            if (!digest) {
                spdlog::error("Cannot derive the ad-hoc catalog identity.");
                return 1;
            }
            library.libraryId = "adhoc:" + *digest;
        }
        library.mediaPath = pathToUtf8(source);
        const auto displayName = library.mediaName && !library.mediaName->empty()
            ? *library.mediaName : directoryNameUtf8(source);
        const auto exportKey = sha256Text(library.libraryId);
        if (!exportKey || library.libraryId.empty()) {
            spdlog::error("Catalog library does not have a stable identity.");
            return 1;
        }
        library.mediaName = "library-" + *exportKey;
        plans.push_back({std::move(library), configuredById == settings->MediaDirectoryList.end()
            ? pathToUtf8(source) : selector, source, sourceKey, displayName, request.catalogJob});
    }
    const auto out = absoluteDisplayPath(outputRoot);
    const auto db = absoluteDisplayPath(sharedCatalogDatabasePath(*settings));
    const auto dbKey = fs::weakly_canonical(db);
    const auto dbParent = fs::weakly_canonical(db.parent_path());
    const auto jobState = fs::weakly_canonical(Jobs::StateDirectory() / "jobs");
    const auto temp = fs::weakly_canonical(fs::temp_directory_path());
    if (std::ranges::any_of(plans, [&](const Plan& plan) {
            const auto key = pathFromUtf8(*plan.library.mediaName);
            return overlaps(dbKey, fs::weakly_canonical(out / "catalog-reports" / key)) ||
                overlaps(dbKey, fs::weakly_canonical(OutputLayout::Catalog(out, key))) ||
                (request.flacMetadataArchive != MetadataSidecarFormat::None &&
                 overlaps(dbKey, fs::weakly_canonical(out / "catalog-archives" / key)));
        })) {
        spdlog::error("Catalog exports or reports overlap the live database.");
        return 1;
    }
    const auto unsafe = [&](const fs::path& root) {
        if (overlaps(dbKey, root) || overlaps(dbParent, root) ||
            isSameOrChildPath(jobState, root) || isSameOrChildPath(temp, root)) return true;
        return std::ranges::any_of(plans, [&](const Plan& plan) {
            const auto key = pathFromUtf8(*plan.library.mediaName);
            return overlaps(fs::weakly_canonical(OutputLayout::Catalog(out, key)), root) ||
                overlaps(fs::weakly_canonical(out / "catalog-reports" / key), root) ||
                (request.flacMetadataArchive != MetadataSidecarFormat::None &&
                    overlaps(fs::weakly_canonical(out / "catalog-archives" / key), root));
        });
    };
    if (std::ranges::any_of(plans, [&](const auto& plan) { return unsafe(plan.sourceKey); }) ||
        std::ranges::any_of(settings->MediaDirectoryList, [&](const auto& entry) {
            return !entry.mediaPath.empty() && unsafe(fs::weakly_canonical(pathFromUtf8(entry.mediaPath)));
        })) {
        spdlog::error("Catalog database, output or staging overlaps a source library.");
        return 1;
    }
    std::vector<CatalogLibraryInfo> committed;
    if (!CatalogDatabase::ListLibraries(db, committed, settings->CatalogStorageKind)) return 1;
    std::map<std::string, std::uint64_t> approvedReplacements;
    for (const auto& approval : request.replacementCatalogs) {
        if (approval.libraryUid.empty() || !approvedReplacements.emplace(
                approval.libraryUid, approval.generation).second) {
            spdlog::error("Catalog replacement approvals contain an empty or duplicate library ID.");
            return 1;
        }
    }
    const bool committedReplacementReplay = replacingCatalogs && !plans.empty() &&
        std::ranges::all_of(plans, [&](const auto& plan) {
            return CatalogDatabase::VerifyCommittedRun(
                db, plan.library.libraryId, plan.job.id, settings->CatalogStorageKind);
        });
    std::map<std::string, std::uint64_t> observedConflicts;
    for (const auto& entry : committed) {
        const auto plan = std::ranges::find_if(plans, [&](const auto& candidate) {
            return candidate.library.libraryId == entry.libraryUid;
        });
        if (unsafe(fs::weakly_canonical(entry.currentRoot)) ||
            (plan != plans.end() && !(isSameOrChildPath(entry.currentRoot, plan->sourceKey) &&
                isSameOrChildPath(plan->sourceKey, entry.currentRoot)))) {
            spdlog::error("Unsafe catalog destination or changed root for '{}'; use Manage catalogs to relink it.",
                entry.libraryUid);
            return 1;
        }
        if (plan != plans.end()) plan->generation = entry.generation;
        const auto conflictingPlan = std::ranges::find_if(plans, [&](const auto& candidate) {
            return candidate.library.libraryId != entry.libraryUid &&
                overlaps(candidate.sourceKey, entry.currentRoot);
        });
        if (conflictingPlan != plans.end()) {
            observedConflicts.emplace(entry.libraryUid, entry.generation);
            if (replacingCatalogs) continue;
            const auto configured = std::ranges::find(settings->MediaDirectoryList, entry.libraryUid,
                &MediaDirectoryElement::libraryId);
            const auto configurationState = configured == settings->MediaDirectoryList.end()
                ? "not in Settings" : configured->isActive ? "enabled in Settings" : "disabled in Settings";
            // A mapped drive letter resolves to its network share, so both roots may look unrelated.
            const auto selectedSource = pathToUtf8(conflictingPlan->source);
            const auto resolvedSource = pathToUtf8(conflictingPlan->sourceKey);
            const auto resolvedNote = selectedSource == resolvedSource
                ? std::string{} : ", resolved as '" + resolvedSource + "'";
            const auto savedKey = fs::weakly_canonical(entry.currentRoot);
            const auto relation = isSameOrChildPath(savedKey, conflictingPlan->sourceKey) &&
                    isSameOrChildPath(conflictingPlan->sourceKey, savedKey) ? "has the same folder as"
                : isSameOrChildPath(savedKey, conflictingPlan->sourceKey) ? "contains"
                : "is inside";
            spdlog::error("Selected collection '{}' ('{}'{}) overlaps saved collection '{}' ('{}'; {}): the selected "
                "folder {} the saved one. Collections in one database cannot overlap, because the same files would be "
                "cataloged twice. The saved catalog remains in this database even when its source is disabled or "
                "removed from Settings. To continue, permanently remove the saved collection (Saved collections > "
                "Remove saved data; menu: Manage catalogs) or select a folder that does not overlap it.",
                conflictingPlan->displayName, selectedSource, resolvedNote,
                entry.name, pathToUtf8(entry.currentRoot), configurationState, relation);
            return 1;
        }
    }
    if (!committedReplacementReplay && observedConflicts != approvedReplacements) {
        spdlog::error(replacingCatalogs
            ? "The saved catalog overlap set or generation differs from the explicit approval. Refresh inventory and confirm again."
            : "The selected source overlaps a saved catalog; explicit replacement approval is required.");
        return 1;
    }
    for (std::size_t i = 0; i < plans.size(); ++i) {
        for (std::size_t j = i + 1; j < plans.size(); ++j) {
            if (overlaps(plans[i].sourceKey, plans[j].sourceKey)) {
                spdlog::error("Selected catalog roots overlap: '{}' and '{}'. "
                    "Select non-overlapping sources before scanning.",
                    pathToUtf8(plans[i].source), pathToUtf8(plans[j].source));
                return 1;
            }
        }
    }
    const auto hasUnfinishedReplacementJob = [&](const std::string& libraryUid) {
        const auto reservation = sha256Text(normalizedCatalogPath(dbKey) + '\n' + libraryUid);
        if (!reservation) return true;
        const auto jobs = Jobs::ListRecords();
        return std::ranges::any_of(jobs, [&](const Jobs::JobRecord& job) {
            return job.catalogReservation == *reservation &&
                (job.status == "running" || job.status == "paused" || job.status == "interrupted" ||
                    job.status == "failed" || job.status == "failed-items" || job.status == "stale");
        });
    };
    if (replacingCatalogs) {
        for (const auto& [libraryUid, generation] : approvedReplacements) {
            (void)generation;
            if (hasUnfinishedReplacementJob(libraryUid)) {
                spdlog::error("Cannot replace saved catalog '{}': another catalog job is unfinished. "
                    "Resume or dismiss that job first.", libraryUid);
                return 1;
            }
        }

        const auto backup = absoluteDisplayPath(pathFromUtf8(request.catalogReplacementBackupPath));
        if (request.catalogReplacementBackupPath.empty()) {
            spdlog::error("Catalog replacement requires backupPath.");
            return 1;
        }
        const auto backupKey = fs::weakly_canonical(backup);
        const auto overlapsDatabase = overlaps(backupKey, dbKey);
        const auto overlapsAnySource = [&](const fs::path& root) { return overlaps(backupKey, root); };
        if (overlapsDatabase || std::ranges::any_of(plans, [&](const Plan& plan) {
                return overlapsAnySource(plan.sourceKey);
            }) || std::ranges::any_of(committed, [&](const CatalogLibraryInfo& entry) {
                return overlapsAnySource(fs::weakly_canonical(entry.currentRoot));
            }) || std::ranges::any_of(settings->MediaDirectoryList, [&](const auto& entry) {
                return !entry.mediaPath.empty() &&
                    overlapsAnySource(fs::weakly_canonical(pathFromUtf8(entry.mediaPath)));
            })) {
            spdlog::error("Catalog replacement backup must be outside the live database and all source roots.");
            return 1;
        }
        std::error_code backupError;
        const auto backupStatus = fs::symlink_status(backup, backupError);
        const bool backupExists = !backupError && backupStatus.type() != fs::file_type::not_found;
        if ((backupError && backupError != std::errc::no_such_file_or_directory) ||
            (backupExists && (!request.catalogJob.resume ||
                !fs::is_regular_file(backupStatus) || PlatformUtils::IsLinkOrReparsePoint(backup)))) {
            spdlog::error("Catalog replacement backup must be a new file (or the validated backup of this resumed job).");
            return 1;
        }
    }
    auto single = request;
    single.catalogLibraries.clear();
    single.fullRescan = request.fullRescan || replacingCatalogs;
    if (replacingCatalogs) {
        single.catalogReplacementBackupPath = pathToUtf8(
            absoluteDisplayPath(pathFromUtf8(request.catalogReplacementBackupPath)));
    }
    single.scanTier = request.scanTierSpecified ? request.scanTier : "catalog";
    single.scanTierSpecified = true;
    CatalogExtractionSelection extractionSelection;
    std::string selectionError;
    if (!CatalogExtractionSelection::FromProfile(single.scanTier,
            request.catalogGroupOverrides, extractionSelection, selectionError)) {
        spdlog::error("Invalid catalog extraction selection: {}", selectionError);
        return 1;
    }
    single.scanTier = extractionSelection.ScanTier();
    if (summary) {
        summary->unit = "libraries cataloged";
        std::cout << "\nCatalog operation outputs:\n"
            << "  Extraction profile: " << extractionSelection.Profile() << '\n'
            << "  Shared SQLite catalog: " << pathToUtf8(db) << '\n'
            << "  JSON export: " << (request.exportCatalogJson ? "enabled" : "disabled") << '\n'
            << "  Original FLAC metadata archive: " << MetadataSidecarFormatKey(request.flacMetadataArchive) << '\n';
        for (auto& plan : plans) {
            std::size_t albums = 0, tracks = 0;
            AlbumCollection collection;
            try {
                for (auto batch : collection.LoadAlbumsCo(plan.source, false, settings->AlbumsSplitThreshold,
                         &plan.discovery.counts, {}, nullptr, false, request.excludedFolders)) {
                    albums += batch->size();
                    for (const auto& album : *batch) tracks += album.trackList.size();
                    plan.discovery.batches.push_back(std::move(batch));
                }
            }
            catch (const fs::filesystem_error& error) {
                return discoveryFailure(plan.source, error.what());
            }
            std::map<std::string, MediaRecord> cachedRecords;
            const bool incrementalPreview = !replacingCatalogs && settings->Incremental && !request.fullRescan;
            if (incrementalPreview && !CatalogDatabase::ReadExtractionCache(db,
                    { plan.library.libraryId, plan.displayName, plan.source, extractionSelection.Profile(),
                        "full", settings->CatalogStorageKind, catalogExtractionFingerprint(*settings),
                        plan.generation, {} },
                    cachedRecords)) {
                spdlog::error("Cannot estimate catalog cache reuse for '{}'.", plan.displayName);
                return 1;
            }
            const auto estimate = collection.EstimateCatalogWork(
                plan.discovery.batches, cachedRecords, extractionSelection, !incrementalPreview);
            std::cout << "\nOperation preview: catalog library\n"
                << "  Input: " << pathToUtf8(plan.source) << '\n'
                << "  Albums: " << albums << "; tracks: " << tracks << '\n'
                << "  Estimated cache reuse: " << estimate.reusableTracks
                << "; estimated metadata rereads: " << estimate.metadataReadTracks << '\n'
                << "  Estimated decode candidates: " << estimate.decodeCandidateTracks
                << "; compressed input: approximately " << estimate.decodeInputBytes << " bytes\n"
                << "  Estimates use the current inventory and committed cache; changed or unreadable files may differ.\n"
                << "  Folders beyond RecursionDirectorySearchDepth: "
                << plan.discovery.counts.skippedDepthFolders.size() << '\n';
            const auto showExtensions = [](const char* label, const auto& counts) {
                if (counts.empty()) return;
                std::cout << "  " << label << ":";
                for (const auto& [extension, count] : counts) {
                    std::cout << ' ' << (extension.empty() ? "(none)" : extension) << '=' << count;
                }
                std::cout << '\n';
            };
            showExtensions("Accepted audio by extension", plan.discovery.counts.audioByExtension);
            showExtensions("Skipped files by extension", plan.discovery.counts.skippedByExtension);
        }
        const auto confirmation = ConfirmPreview();
        if (confirmation != MenuConfirmation::Run) return cancelledMenuResult(confirmation);
        summary->Start();
    }
    for (auto& plan : plans) {
        single.inputPath = plan.selector;
        single.catalogBaseGeneration = request.catalogBaseGeneration.value_or(plan.generation);
        if (!bindJob(plan.job, single)) return 1;
        const auto reservation = sha256Text(normalizedCatalogPath(dbKey) + '\n' + plan.library.libraryId);
        if (!reservation) {
            spdlog::error("Cannot derive the catalog reservation key.");
            return 1;
        }
        plan.job.catalogReservation = *reservation;
    }
    struct RestoreTier {
        std::string& setting;
        std::string previous;
        ~RestoreTier() { setting.swap(previous); }
    } restoreTier{settings->ScanTier, settings->ScanTier};
    struct RestoreGroupOverrides {
        std::map<std::string, bool>& setting;
        std::map<std::string, bool> previous;
        ~RestoreGroupOverrides() { setting.swap(previous); }
    } restoreGroupOverrides{settings->CatalogGroupOverrides, settings->CatalogGroupOverrides};
    settings->ScanTier = single.scanTier;
    settings->CatalogGroupOverrides = request.catalogGroupOverrides;

    const auto exportArchives = [&](const DirectoryContentEntryList& albums,
        const fs::path& root, ScanReport& report, const fs::path& archives) {
            std::string error;
            PlatformUtils::ScopedCurrentDirectory anchor;
            std::error_code ec;
            if (!anchor.EnterValidatedDirectory(archives, root, true)) {
                error = "Cannot safely enter the archive output directory.";
            } else {
                const auto installed = anchor.ResolvePath(pathFromUtf8(report.runId));
                const auto installedStatus = fs::symlink_status(installed, ec);
                const bool missing = ec == std::errc::no_such_file_or_directory ||
                    (!ec && installedStatus.type() == fs::file_type::not_found);
                if (missing) ec.clear();
                const auto staged = uniqueSiblingPath(installed, ".archive-");
                if (!missing) {
                    ScanManifestData manifest;
                    if (!ec && fs::is_directory(installedStatus) &&
                        !PlatformUtils::IsLinkOrReparsePoint(installed) &&
                        parseScanManifest(installed / "scan-manifest.json", manifest) &&
                        manifest.id == report.runId &&
                        validateScanManifest(installed, {}, nullptr, nullptr, true) &&
                        anchor.IsAnchored(archives) && anchor.Restore()) return true;
                    error = "The existing run archive could not be validated.";
                } else if (fs::create_directory(staged, ec)) {
                    ScanManifestData manifest;
                    manifest.id = report.runId;
                    manifest.excludedFolders = report.excludedFolders;
                    if (archiveBatchMetadata(albums, root, staged, manifest, request.flacMetadataArchive,
                                                report.diagnostics) &&
                                            writeScanManifest(staged, manifest, request.flacMetadataArchive, true)) {
                        if (anchor.IsAnchored(archives)) fs::rename(staged, installed, ec);
                        else ec = std::make_error_code(std::errc::state_not_recoverable);
                        if (!ec) {
                            if (anchor.Restore()) return true;
                            error = "Could not restore the working directory after archive installation.";
                        }
                    }
                    if (error.empty()) {
                        error = ec ? ec.message() : "Archive verification or manifest creation failed.";
                        fs::remove_all(staged, ec);
                        if (ec) spdlog::warn("Cannot clean archive staging directory: {}", ec.message());
                    }
                } else {
                    error = ec ? ec.message() : "Archive staging directory already exists.";
                }
            }
            spdlog::error("SQLite committed, but FLAC archive export failed: {}", error);
            report.diagnostics.push_back({std::nullopt, std::nullopt,
                {"metadata_archive", "flac", DiagnosticCode::ScanMetadataArchiveFailed,
                    DiagnosticSeverity::Error, error}});
            return false;
    };
    int result = 0;
    for (auto& plan : plans) {
        const auto& library = plan.library;
        const auto key = pathFromUtf8(*library.mediaName);
        const auto archives = out / "catalog-archives" / key;
        CatalogLibraryOptions catalog{
            library.libraryId, plan.displayName, plan.source, extractionSelection.Profile(),
            request.excludedFolders.empty() ? "full" : "partial",
            settings->CatalogStorageKind, catalogExtractionFingerprint(*settings),
            request.catalogBaseGeneration.value_or(plan.generation), plan.job.id, request.excludedFolders
        };
        catalog.replacementCatalogs = request.replacementCatalogs;
        if (replacingCatalogs) {
            catalog.replacementBackupPath =
                absoluteDisplayPath(pathFromUtf8(request.catalogReplacementBackupPath));
        }
        CatalogScanPublication publication;
        publication.reportRoot = out / "catalog-reports" / key;
        publication.excludedFolders = request.excludedFolders;
        if (!request.excludedFolders.empty()) {
            if (plan.job.id.empty()) {
                spdlog::error("A scoped catalog publication requires a persistent run ID.");
                return 1;
            }
            publication.scopedExport = publication.reportRoot / "partial" / pathFromUtf8(plan.job.id);
        }
        publication.exportJson = request.exportCatalogJson;
        publication.continueOnError = request.catalogContinueOnError;
        publication.maxErrors = request.maxErrors.value_or(0);
        bool published = false;
        auto approval = MenuConfirmation::Run;
        publication.canceled = [&] { return approval != MenuConfirmation::Run; };
        publication.commit = [&](const auto& albums, const auto& failures) {
            catalog.failures = failures;
            if (replacingCatalogs) {
                for (const auto& approval : request.replacementCatalogs) {
                    if (hasUnfinishedReplacementJob(approval.libraryUid)) {
                        spdlog::error("Cannot replace saved catalog '{}': another catalog job became unfinished.",
                            approval.libraryUid);
                        return false;
                    }
                }
            }
            bool allowMassRemoval = request.allowMassRemoval;
            if (summary || request.interactiveCatalogResume) {
                CatalogRemovalPreview preview;
                if (!CatalogDatabase::PreviewReconciliation(albums, catalog, db, preview)) return false;
                if (preview.generation == catalog.expectedGeneration) {
                    std::cout << "\nCatalog reconciliation preview for '" << plan.displayName << "': "
                        << preview.filesToRemove << " of " << preview.presentFiles
                        << " currently present files would be removed.\n";
                    if (preview.RequiresMassRemovalApproval()) {
                        std::cout << "This exceeds the automatic safety threshold (>20% or >500 files).\n";
                        approval = ConfirmRemovalApproval();
                        if (approval != MenuConfirmation::Run) return false;
                        allowMassRemoval = true;
                    }
                }
            }
            const auto importCatalog = [&] {
                CatalogImportResult imported;
                published = CatalogDatabase::Import(albums, catalog, db, allowMassRemoval, &imported);
                if (published) {
                    spdlog::info("SQLite catalog committed for '{}' at '{}'.", plan.displayName, pathToUtf8(db));
                    if (!imported.replayed) {
                        RunLogging::CatalogRescanSummary counts{ plan.library.libraryId,
                            single.fullRescan ? "deep" : "quick" };
                        for (const auto& album : albums) {
                            for (const auto& track : album.trackList) {
                                ++(track.catalogRecordReused ? counts.reusedTracks : counts.readTracks);
                            }
                        }
                        counts.removedFiles = imported.filesRemoved;
                        spdlog::info("{} rescan of '{}': {} unchanged file(s) reused, {} file(s) read, "
                            "{} missing file(s) marked removed.", single.fullRescan ? "Deep" : "Quick",
                            plan.displayName, counts.reusedTracks, counts.readTracks, counts.removedFiles);
                        RunLogging::EmitCatalogSummary(std::move(counts));
                    }
                }
                return published;
            };
            if (!request.exportCatalogJson) {
                RunLogging::PhaseProgress progress(
                    "Publishing SQLite catalog", std::nullopt, "records", "", "scan.publication");
                const bool imported = importCatalog();
                progress.Finish(imported);
                return imported;
            }
            return importCatalog();
        };
        if (request.flacMetadataArchive != MetadataSidecarFormat::None) {
            publication.exportArchives = [&](const auto& albums, const auto& root, auto& report) {
                return exportArchives(albums, root, report, archives);
            };
        }
        std::vector<DirectoryContentEntryList> albums(1);
        const auto status = ScanFolderAndCreateJSON({library}, true, out, MetadataSidecarFormat::None, false, nullptr, single.fullRescan,
            [&](const auto&) { return plan.job; }, &albums, &publication, summary ? &plan.discovery : nullptr);
        if (summary) {
            if (published) {
                if (summary->completed++ == 0) summary->outputs.push_back(db);
                summary->outputs.push_back(publication.reportRoot);
                if (request.exportCatalogJson) summary->outputs.push_back(publication.scopedExport.empty()
                    ? OutputLayout::Catalog(out, key) : publication.scopedExport);
                if (request.flacMetadataArchive != MetadataSidecarFormat::None) summary->outputs.push_back(archives);
            }
            if (status == ScanPausedResult) {
                summary->pausedJob = plan.job.id;
            }
            if (status != 0 || approval != MenuConfirmation::Run) {
                for (auto remaining = &plan + 1; remaining != plans.data() + plans.size(); ++remaining) {
                    summary->notStarted.push_back(remaining->source);
                }
            }
        }
        if (approval != MenuConfirmation::Run) {
            if (summary) {
                summary->reviewStopped = true;
                summary->outputDescription = "Catalog publication canceled for the current library.";
            }
            return status != 0 ? status : cancelledMenuResult(approval);
        }
        if (status == ScanPausedResult || (status != 0 && !result)) result = status;
        if (status == ScanPausedResult || (status != 0 && (summary || !published))) break;
    }
    return result;
}

int ApplicationServiceOperations::Catalog(const CommandLineOptions& request, const fs::path& outputRoot,
    const std::function<bool(Jobs::JobBinding&, const CommandLineOptions&)>& bindJob)
{
    return runCatalog(request, outputRoot, bindJob);
}

int CatalogConfiguredLibraries(std::vector<MediaDirectoryElement> libraries,
    const fs::path& outputRoot, ManualOperationSummary& summary)
{
    const auto settings = AppSettingsJson::AppSetting();
    CommandLineOptions request;
    request.action = CommandAction::Catalog;
    request.flacMetadataArchive = settings->ScanFlacMetadataArchives;
    request.scanTier = settings->ScanTier;
    request.scanTierSpecified = true;
    const auto choice = ConfigureMenuCatalog(request.scanTier, request.flacMetadataArchive,
        request.exportCatalogJson, request.fullRescan, request.catalogGroupOverrides,
        settings->MediaDirectoryList, libraries);
    if (choice != MenuConfirmation::Run) return cancelledMenuResult(choice);
    for (const auto& library : libraries) request.catalogLibraries.push_back(library.libraryId);
    const auto status = runCatalog(request, outputRoot, [&](Jobs::JobBinding& job, const CommandLineOptions& single) {
        job = ApplicationServices::NewJob(single, outputRoot);
        return !job.id.empty();
    }, &summary);
    return status == ScanPausedResult ? 0 : status;
}

int ApplicationServiceOperations::ListSourceFolders(const CommandLineOptions& options)
{
    const auto parent = pathFromUtf8(options.sourceFoldersParent);
    std::set<std::string> children;
    if (!options.sourceFoldersLibraryId.empty()) {
        const auto settings = AppSettingsJson::AppSetting();
        std::vector<CatalogCurrentFile> files;
        if (!CatalogDatabase::ReadCurrentFiles(sharedCatalogDatabasePath(*settings),
                options.sourceFoldersLibraryId, files, settings->CatalogStorageKind)) return 1;
        for (const auto& file : files) {
            const auto folder = pathFromUtf8(file.relativePath).parent_path();
            const auto mismatch = std::ranges::mismatch(parent, folder, SourceFolderScope::SameComponent);
            if (mismatch.in1 == parent.end() && mismatch.in2 != folder.end()) {
                children.insert(pathToUtf8(*mismatch.in2));
            }
        }
    } else {
        auto root = pathFromUtf8(options.inputPath);
        if (!root.is_absolute() || options.inputPath.find('\0') != std::string::npos) {
            spdlog::error("Folder browsing requires an absolute source path.");
            return 1;
        }
        root = scanOutputIoPath(root);
        if (!fs::is_directory(root) || PlatformUtils::IsLinkOrReparsePoint(root)) {
            spdlog::error("The folder browser source is not an accessible, non-link directory.");
            return 1;
        }
        for (const auto& component : parent) {
            root /= component;
            if (!fs::is_directory(root) || PlatformUtils::IsLinkOrReparsePoint(root)) {
                spdlog::error("The requested folder is not an accessible, non-link directory.");
                return 1;
            }
        }
        for (const auto& entry : fs::directory_iterator(root)) {
            if (!PlatformUtils::IsLinkOrReparsePoint(entry.path()) && entry.is_directory()) {
                const auto name = pathToUtf8(entry.path().filename());
                if (SourceFolderScope::IsRelativeFolder(name)) children.insert(name);
            }
        }
    }
    rapidjson::StringBuffer buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    writer.StartObject();
    writer.Key("sourceFolders");
    writer.StartArray();
    for (const auto& name : children) writer.String(name.data(), static_cast<rapidjson::SizeType>(name.size()));
    writer.EndArray();
    writer.EndObject();
    std::cout << buffer.GetString() << '\n';
    return 0;
}

int ApplicationServiceOperations::ListSharedCatalogs(std::ostream& output)
{
    const auto settings = AppSettingsJson::AppSetting();
    const auto database = absoluteDisplayPath(sharedCatalogDatabasePath(*settings));
    std::vector<CatalogLibraryInfo> libraries;
    RunLogging::PhaseProgress progress(
        "Reading SQLite catalog inventory", std::nullopt, "collections", "", "catalog.inventory");
    if (!CatalogDatabase::ListLibraries(database, libraries, settings->CatalogStorageKind)) return 1;
    std::set<std::string> registered;
    const auto pathsOverlap = [](const fs::path& leftPath, const fs::path& rightPath) {
        std::error_code leftError, rightError;
        const auto left = fs::weakly_canonical(leftPath, leftError);
        const auto right = fs::weakly_canonical(rightPath, rightError);
        return !leftError && !rightError &&
            (isSameOrChildPath(left, right) || isSameOrChildPath(right, left));
    };
    for (const auto& library : libraries) {
        registered.insert(library.libraryUid);
        const auto configured = std::ranges::find(settings->MediaDirectoryList, library.libraryUid,
            &MediaDirectoryElement::libraryId);
        CatalogInventoryEntry entry;
        entry.name = library.name;
        entry.libraryUid = library.libraryUid;
        entry.sourcePath = library.currentRoot;
        entry.catalogPath = database;
        entry.active = configured != settings->MediaDirectoryList.end() && configured->isActive;
        entry.albumCount = library.albumCount;
        entry.trackCount = library.fileCount;
        entry.lifecycleState = library.lifecycleState;
        entry.latestFullRunUtc = library.latestFullRunUtc;
        entry.generation = library.generation;
        entry.configuredState = configured == settings->MediaDirectoryList.end() ? "not-configured"
            : configured->isActive ? "enabled" : "disabled";
        entry.contentKey = library.libraryUid + ":" + std::to_string(library.generation);
        if (library.lifecycleState != "active") {
            entry.status = "forgotten";
            entry.reason = "Excluded from matching; saved catalog records remain.";
        }
        else if (configured != settings->MediaDirectoryList.end() &&
            normalizedCatalogPath(pathFromUtf8(configured->mediaPath)) != normalizedCatalogPath(library.currentRoot)) {
            entry.status = "invalid";
            entry.reason = "Configured source root changed; relink the catalog.";
        } else if (!fs::is_directory(library.currentRoot)) {
            entry.status = "source-missing";
            entry.reason = "Catalog source directory is unavailable.";
        } else if (library.latestRunId.empty()) {
            entry.status = "not-scanned";
            entry.reason = "No catalog run has been committed.";
        } else {
            entry.status = "ready";
            if (library.latestRunScope == "partial") entry.reason = "Latest refresh covered only selected folders.";
        }
        for (const auto& other : settings->MediaDirectoryList) {
            if (other.libraryId == library.libraryUid || other.mediaPath.empty()) continue;
            const auto otherPath = pathFromUtf8(other.mediaPath);
            if (!pathsOverlap(library.currentRoot, otherPath)) continue;
            entry.conflicts.push_back({ other.libraryId, other.outputName(),
                fs::weakly_canonical(otherPath), other.isActive });
        }
        for (const auto& other : libraries) {
            if (other.libraryUid == library.libraryUid ||
                std::ranges::any_of(entry.conflicts, [&](const auto& conflict) {
                    return conflict.libraryUid == other.libraryUid;
                }) || !pathsOverlap(library.currentRoot, other.currentRoot)) continue;
            entry.conflicts.push_back({ other.libraryUid, other.name, other.currentRoot, false });
        }
        writeCatalogInventoryRecord(output, entry);
        progress.Advance();
    }
    for (const auto& library : settings->MediaDirectoryList) {
        if (library.mediaPath.empty() || registered.contains(library.libraryId)) continue;
        CatalogInventoryEntry entry;
        entry.name = library.outputName();
        entry.libraryUid = library.libraryId;
        entry.sourcePath = absoluteDisplayPath(pathFromUtf8(library.mediaPath));
        entry.catalogPath = database;
        entry.active = library.isActive;
        entry.status = "not-scanned";
        entry.reason = "No complete catalog run has been committed.";
        entry.configuredState = library.isActive ? "enabled" : "disabled";
        for (const auto& other : settings->MediaDirectoryList) {
            if (other.libraryId == library.libraryId || other.mediaPath.empty()) continue;
            const auto otherPath = pathFromUtf8(other.mediaPath);
            if (!pathsOverlap(entry.sourcePath, otherPath)) continue;
            entry.conflicts.push_back({ other.libraryId, other.outputName(),
                fs::weakly_canonical(otherPath), other.isActive });
        }
        for (const auto& other : libraries) {
            if (other.libraryUid == library.libraryId ||
                std::ranges::any_of(entry.conflicts, [&](const auto& conflict) {
                    return conflict.libraryUid == other.libraryUid;
                }) || !pathsOverlap(entry.sourcePath, other.currentRoot)) continue;
            entry.conflicts.push_back({ other.libraryUid, other.name, other.currentRoot, false });
        }
        writeCatalogInventoryRecord(output, entry);
        progress.Advance();
    }
    progress.Finish(static_cast<bool>(output));
    return output ? 0 : 1;
}

namespace
{
bool findCatalogForMaintenance(const CommandLineOptions& options, fs::path& databasePath,
    std::shared_ptr<AppSettingsJson>& settings, CatalogLibraryInfo& library)
{
    settings = AppSettingsJson::AppSetting();
    if (!settings) {
        spdlog::error("Cannot load settings for catalog maintenance.");
        return false;
    }
    databasePath = absoluteDisplayPath(sharedCatalogDatabasePath(*settings));
    std::uint64_t expectedGeneration{};
    const auto parsed = std::from_chars(options.catalogMaintenanceGeneration.data(),
        options.catalogMaintenanceGeneration.data() + options.catalogMaintenanceGeneration.size(),
        expectedGeneration);
    if (parsed.ec != std::errc{} ||
        parsed.ptr != options.catalogMaintenanceGeneration.data() + options.catalogMaintenanceGeneration.size()) {
        spdlog::error("Catalog maintenance requires a valid expected generation.");
        return false;
    }
    std::vector<CatalogLibraryInfo> libraries;
    if (!CatalogDatabase::ListLibraries(databasePath, libraries, settings->CatalogStorageKind)) return false;
    const auto selected = std::ranges::find(libraries, options.catalogMaintenanceLibraryId,
        &CatalogLibraryInfo::libraryUid);
    if (selected == libraries.end() || selected->generation != expectedGeneration) {
        spdlog::error("The saved collection changed or no longer exists. Refresh the collection list and try again.");
        return false;
    }
    library = *selected;
    const auto reservation = sha256Text(normalizedCatalogPath(databasePath) + '\n' + library.libraryUid);
    if (!reservation) {
        spdlog::error("Cannot identify catalog reservations for '{}'.", library.name);
        return false;
    }
    const auto jobs = Jobs::ListRecords();
    const auto activeJob = std::ranges::find_if(jobs, [&](const Jobs::JobRecord& job) {
        return job.catalogReservation == *reservation &&
            (job.status == "running" || job.status == "paused" || job.status == "interrupted" ||
                job.status == "failed" || job.status == "failed-items" || job.status == "stale");
    });
    if (activeJob != jobs.end()) {
        spdlog::error("Cannot change saved collection '{}' while catalog job '{}' is {}. "
            "Resume or dismiss that job first.", library.name, activeJob->id, activeJob->status);
        return false;
    }
    return true;
}

bool backupPathIsSafe(const fs::path& backupPath, const fs::path& databasePath,
    const std::shared_ptr<AppSettingsJson>& settings, const std::vector<CatalogLibraryInfo>& libraries)
{
    const auto backupKey = fs::weakly_canonical(backupPath);
    const auto databaseKey = fs::weakly_canonical(databasePath);
    const auto overlaps = [](const fs::path& left, const fs::path& right) {
        return isSameOrChildPath(left, right) || isSameOrChildPath(right, left);
    };
    if (overlaps(backupKey, databaseKey)) {
        spdlog::error("Catalog backup destination overlaps the live database.");
        return false;
    }
    for (const auto& library : libraries) {
        if (overlaps(backupKey, fs::weakly_canonical(library.currentRoot))) {
            spdlog::error("Catalog backup destination overlaps saved source '{}'.",
                pathToUtf8(library.currentRoot));
            return false;
        }
    }
    for (const auto& configured : settings->MediaDirectoryList) {
        if (configured.mediaPath.empty()) continue;
        if (overlaps(backupKey, fs::weakly_canonical(pathFromUtf8(configured.mediaPath)))) {
            spdlog::error("Catalog backup destination overlaps configured source '{}'.",
                configured.mediaPath);
            return false;
        }
    }
    return true;
}
}

int ApplicationServiceOperations::ForgetCatalog(const CommandLineOptions& options)
{
    fs::path databasePath;
    std::shared_ptr<AppSettingsJson> settings;
    CatalogLibraryInfo library;
    if (!findCatalogForMaintenance(options, databasePath, settings, library)) return 1;
    if (library.lifecycleState == "forgotten") {
        std::cout << "Collection is already excluded from matching; its saved records remain.\n";
        return 0;
    }
    if (!CatalogDatabase::ForgetLibrary(databasePath, library, settings->CatalogStorageKind)) return 1;
    std::cout << "Collection excluded from matching. Its saved records, exports, source files, and root reservation remain.\n";
    return 0;
}

int ApplicationServiceOperations::DeleteCatalog(const CommandLineOptions& options)
{
    fs::path databasePath;
    std::shared_ptr<AppSettingsJson> settings;
    CatalogLibraryInfo library;
    if (!findCatalogForMaintenance(options, databasePath, settings, library)) return 1;
    std::vector<CatalogLibraryInfo> libraries;
    if (!CatalogDatabase::ListLibraries(databasePath, libraries, settings->CatalogStorageKind)) return 1;
    const auto backupPath = absoluteDisplayPath(pathFromUtf8(options.catalogBackupPath));
    if (!backupPathIsSafe(backupPath, databasePath, settings, libraries)) return 1;
    if (!CatalogDatabase::Backup(databasePath, backupPath, settings->CatalogStorageKind)) return 1;
    if (!CatalogDatabase::DeleteLibrary(databasePath, library, settings->CatalogStorageKind)) return 1;
    std::cout << "Saved collection data permanently removed. Database backup: "
        << pathToUtf8(backupPath) << ". Source files and external exports were not changed.\n";
    return 0;
}

namespace
{
using DatabaseJsonWriter = rapidjson::Writer<rapidjson::StringBuffer>;

void writeJsonString(DatabaseJsonWriter& writer, const char* key, std::string_view value)
{
    writer.Key(key);
    writer.String(value.data(), static_cast<rapidjson::SizeType>(value.size()));
}

void writeJsonCounts(DatabaseJsonWriter& writer, const char* key, const std::map<std::string, std::uint64_t>& counts)
{
    writer.Key(key);
    writer.StartObject();
    for (const auto& [name, count] : counts) {
        writer.Key(name.c_str(), static_cast<rapidjson::SizeType>(name.size()));
        writer.Uint64(count);
    }
    writer.EndObject();
}

template<typename Body>
void printDatabaseRecord(const char* type, Body&& body)
{
    rapidjson::StringBuffer buffer;
    DatabaseJsonWriter writer(buffer);
    writer.StartObject();
    writeJsonString(writer, "type", type);
    body(writer);
    writer.EndObject();
    std::cout << buffer.GetString() << '\n';
}

// Whole-database changes must not race any catalog job that could still publish to this database.
bool databaseHasNoCatalogJobs(const fs::path& databasePath, const AppSettingsJson& settings,
    const std::vector<CatalogLibraryInfo>& libraries)
{
    std::set<std::string> libraryUids;
    for (const auto& library : libraries) libraryUids.insert(library.libraryUid);
    for (const auto& configured : settings.MediaDirectoryList) {
        if (!configured.libraryId.empty()) libraryUids.insert(configured.libraryId);
    }
    std::map<std::string, std::string> reservations;
    for (const auto& uid : libraryUids) {
        const auto reservation = sha256Text(normalizedCatalogPath(databasePath) + '\n' + uid);
        if (!reservation) {
            spdlog::error("Cannot identify catalog reservations for this database.");
            return false;
        }
        reservations.emplace(*reservation, uid);
    }
    for (const auto& job : Jobs::ListRecords()) {
        if (!reservations.contains(job.catalogReservation)) continue;
        if (job.status == "running" || job.status == "paused" || job.status == "interrupted" ||
            job.status == "failed" || job.status == "failed-items" || job.status == "stale") {
            spdlog::error("Cannot change the catalog database while catalog job '{}' is {}. "
                "Resume or dismiss that job first.", job.id, job.status);
            return false;
        }
    }
    return true;
}

bool databaseRequiresBackupPath(const CommandLineOptions& options, const char* operation)
{
    if (!options.catalogBackupPath.empty()) return true;
    spdlog::error("{} requires a database backup path.", operation);
    return false;
}

int databaseInfo(const fs::path& databasePath, const AppSettingsJson& settings)
{
    CatalogDatabaseInfo info;
    if (!CatalogDatabase::ReadDatabaseInfo(databasePath, info, settings.CatalogStorageKind)) return 1;
    printDatabaseRecord("databaseInfo", [&](DatabaseJsonWriter& writer) {
        writeJsonString(writer, "databasePath", pathToUtf8(databasePath));
        writer.Key("exists"); writer.Bool(info.exists);
        writer.Key("fileBytes"); writer.Uint64(info.fileBytes);
        writer.Key("walBytes"); writer.Uint64(info.walBytes);
        writer.Key("pageSize"); writer.Int64(info.pageSize);
        writer.Key("pageCount"); writer.Int64(info.pageCount);
        writer.Key("freelistCount"); writer.Int64(info.freelistCount);
        writeJsonString(writer, "journalMode", info.journalMode);
        writeJsonString(writer, "schemaVersion", info.schemaVersion);
        writeJsonString(writer, "createdUtc", info.createdUtc);
        writeJsonString(writer, "sqliteVersion", info.sqliteVersion);
        writer.Key("activeCollections"); writer.Uint64(info.activeLibraries);
        writer.Key("forgottenCollections"); writer.Uint64(info.forgottenLibraries);
        writer.Key("runs"); writer.Uint64(info.runs);
        writer.Key("currentAlbums"); writer.Uint64(info.currentAlbums);
        writer.Key("currentFiles"); writer.Uint64(info.currentFiles);
        writer.Key("removedAlbums"); writer.Uint64(info.removedAlbums);
        writer.Key("removedFiles"); writer.Uint64(info.removedFiles);
    });
    return 0;
}

int databaseStatistics(const CommandLineOptions& options, const fs::path& databasePath,
    const AppSettingsJson& settings)
{
    CatalogStatistics statistics;
    if (!CatalogDatabase::ReadStatistics(databasePath, options.databaseLibraryIds, statistics,
            settings.CatalogStorageKind)) return 1;
    printDatabaseRecord("catalogStatistics", [&](DatabaseJsonWriter& writer) {
        writer.Key("albums"); writer.Uint64(statistics.albums);
        writer.Key("files"); writer.Uint64(statistics.files);
        writer.Key("totalBytes"); writer.Uint64(statistics.totalBytes);
        writer.Key("totalDurationSeconds"); writer.Double(statistics.totalDurationSeconds);
        writeJsonCounts(writer, "formats", statistics.formats);
        writeJsonCounts(writer, "sampleRates", statistics.sampleRates);
        writeJsonCounts(writer, "bitDepths", statistics.bitDepths);
        writeJsonCounts(writer, "channels", statistics.channels);
        writeJsonCounts(writer, "missingTags", statistics.missingTags);
        writeJsonCounts(writer, "findingSeverities", statistics.findingSeverities);
        writeJsonCounts(writer, "findingCodes", statistics.findingCodes);
    });
    return 0;
}

int databaseMissingFiles(const CommandLineOptions& options, const fs::path& databasePath,
    const AppSettingsJson& settings)
{
    constexpr std::size_t maximumReportedPaths = 1000;
    std::vector<CatalogLibraryInfo> libraries;
    if (!CatalogDatabase::ListLibraries(databasePath, libraries, settings.CatalogStorageKind)) return 1;
    for (const auto& id : options.databaseLibraryIds) {
        if (std::ranges::find(libraries, id, &CatalogLibraryInfo::libraryUid) == libraries.end()) {
            spdlog::error("No saved collection has library ID '{}'.", id);
            return 1;
        }
    }
    for (const auto& library : libraries) {
        if (library.lifecycleState != "active") continue;
        if (!options.databaseLibraryIds.empty() &&
            std::ranges::find(options.databaseLibraryIds, library.libraryUid) == options.databaseLibraryIds.end()) {
            continue;
        }
        std::vector<CatalogCurrentFile> files;
        if (!CatalogDatabase::ReadCurrentFiles(databasePath, library.libraryUid, files,
                settings.CatalogStorageKind)) return 1;
        std::error_code rootError;
        const bool rootAvailable = fs::is_directory(library.currentRoot, rootError);
        std::vector<std::string> missing;
        std::uint64_t missingCount = 0;
        RunLogging::PhaseProgress progress("Checking saved file paths", files.size(), "files", "",
            "database.missingFiles");
        progress.SetDetail(library.name);
        if (rootAvailable) {
            for (const auto& file : files) {
                std::error_code error;
                const auto status = fs::symlink_status(library.currentRoot / pathFromUtf8(file.relativePath), error);
                if (status.type() != fs::file_type::regular) {
                    ++missingCount;
                    if (missing.size() < maximumReportedPaths) missing.push_back(file.relativePath);
                }
                progress.Advance();
            }
        } else {
            missingCount = files.size();
        }
        progress.Finish(true);
        printDatabaseRecord("missingFiles", [&](DatabaseJsonWriter& writer) {
            writeJsonString(writer, "libraryId", library.libraryUid);
            writeJsonString(writer, "name", library.name);
            writeJsonString(writer, "sourcePath", pathToUtf8(library.currentRoot));
            writer.Key("rootAvailable"); writer.Bool(rootAvailable);
            writer.Key("checked"); writer.Uint64(rootAvailable ? files.size() : 0);
            writer.Key("savedFiles"); writer.Uint64(files.size());
            writer.Key("missing"); writer.Uint64(missingCount);
            writer.Key("missingPaths");
            writer.StartArray();
            for (const auto& path : missing) writer.String(path.data(), static_cast<rapidjson::SizeType>(path.size()));
            writer.EndArray();
            writer.Key("truncated"); writer.Bool(rootAvailable && missingCount > missing.size());
        });
    }
    return 0;
}

// One record per selected active collection with its tracks that the latest covering run could not read.
int databaseCatalogFailures(const CommandLineOptions& options, const fs::path& databasePath,
    const AppSettingsJson& settings)
{
    constexpr std::size_t maximumReportedFailures = 1000;
    std::vector<CatalogLibraryInfo> libraries;
    if (!CatalogDatabase::ListLibraries(databasePath, libraries, settings.CatalogStorageKind)) return 1;
    for (const auto& id : options.databaseLibraryIds) {
        if (std::ranges::find(libraries, id, &CatalogLibraryInfo::libraryUid) == libraries.end()) {
            spdlog::error("No saved collection has library ID '{}'.", id);
            return 1;
        }
    }
    std::vector<CatalogFailureInfo> failures;
    if (!CatalogDatabase::ReadFailures(databasePath, options.databaseLibraryIds, failures,
            settings.CatalogStorageKind)) return 1;
    for (const auto& library : libraries) {
        if (library.lifecycleState != "active") continue;
        if (!options.databaseLibraryIds.empty() &&
            std::ranges::find(options.databaseLibraryIds, library.libraryUid) == options.databaseLibraryIds.end()) {
            continue;
        }
        std::vector<const CatalogFailureInfo*> own;
        for (const auto& failure : failures) {
            if (failure.libraryUid == library.libraryUid) own.push_back(&failure);
        }
        printDatabaseRecord("catalogFailures", [&](DatabaseJsonWriter& writer) {
            writeJsonString(writer, "libraryId", library.libraryUid);
            writeJsonString(writer, "name", library.name);
            writeJsonString(writer, "sourcePath", pathToUtf8(library.currentRoot));
            writer.Key("failed"); writer.Uint64(own.size());
            writer.Key("failures");
            writer.StartArray();
            for (std::size_t index = 0; index < own.size() && index < maximumReportedFailures; ++index) {
                const auto& failure = *own[index];
                writer.StartObject();
                writeJsonString(writer, "path", failure.relativePath);
                writeJsonString(writer, "album", failure.albumRelativePath);
                writeJsonString(writer, "stage", failure.stage);
                writeJsonString(writer, "code", failure.code);
                writeJsonString(writer, "message", failure.message);
                writeJsonString(writer, "runId", failure.runId);
                writeJsonString(writer, "firstFailedUtc", failure.firstFailedUtc);
                writeJsonString(writer, "lastFailedUtc", failure.lastFailedUtc);
                writer.Key("attempts"); writer.Uint64(failure.attempts);
                writer.Key("hasPreviousRecord"); writer.Bool(failure.hasPreviousRecord);
                writer.EndObject();
            }
            writer.EndArray();
            writer.Key("truncated"); writer.Bool(own.size() > maximumReportedFailures);
        });
    }
    return 0;
}
}

int ApplicationServiceOperations::Database(const CommandLineOptions& options)
{
    const auto settings = AppSettingsJson::AppSetting();
    if (!settings) {
        spdlog::error("Cannot load settings for database maintenance.");
        return 1;
    }
    const auto databasePath = absoluteDisplayPath(sharedCatalogDatabasePath(*settings));
    const auto& command = options.databaseCommand;
    if (command == "info") return databaseInfo(databasePath, *settings);
    if (command == "statistics") return databaseStatistics(options, databasePath, *settings);
    if (command == "missingFiles") return databaseMissingFiles(options, databasePath, *settings);
    if (command == "catalogFailures") return databaseCatalogFailures(options, databasePath, *settings);
    if (command == "check") {
        if (!CatalogDatabase::Validate(databasePath, settings->CatalogStorageKind)) return 1;
        printDatabaseRecord("databaseCheck", [&](DatabaseJsonWriter& writer) {
            writer.Key("ok"); writer.Bool(true);
        });
        return 0;
    }

    std::vector<CatalogLibraryInfo> libraries;
    if (!CatalogDatabase::ListLibraries(databasePath, libraries, settings->CatalogStorageKind)) return 1;
    const auto backupPath = options.catalogBackupPath.empty()
        ? fs::path{} : absoluteDisplayPath(pathFromUtf8(options.catalogBackupPath));
    const auto takeBackup = [&](const char* operation) {
        return databaseRequiresBackupPath(options, operation) &&
            backupPathIsSafe(backupPath, databasePath, settings, libraries) &&
            CatalogDatabase::Backup(databasePath, backupPath, settings->CatalogStorageKind);
    };

    if (command == "backup") {
        if (!takeBackup("Backup")) return 1;
        printDatabaseRecord("databaseBackup", [&](DatabaseJsonWriter& writer) {
            writeJsonString(writer, "backupPath", pathToUtf8(backupPath));
        });
        return 0;
    }
    if (command == "optimize") {
        if (!databaseHasNoCatalogJobs(databasePath, *settings, libraries)) return 1;
        CatalogDatabaseInfo before;
        CatalogDatabaseInfo after;
        if (!CatalogDatabase::ReadDatabaseInfo(databasePath, before, settings->CatalogStorageKind)) return 1;
        if (!before.exists) {
            spdlog::error("No catalog database exists yet at '{}'. Build a catalog to create it.",
                pathToUtf8(databasePath));
            return 1;
        }
        if (!CatalogDatabase::Optimize(databasePath, settings->CatalogStorageKind) ||
            !CatalogDatabase::ReadDatabaseInfo(databasePath, after, settings->CatalogStorageKind)) return 1;
        printDatabaseRecord("databaseOptimized", [&](DatabaseJsonWriter& writer) {
            writer.Key("bytesBefore"); writer.Uint64(before.fileBytes + before.walBytes);
            writer.Key("bytesAfter"); writer.Uint64(after.fileBytes + after.walBytes);
        });
        return 0;
    }
    if (command == "restore") {
        if (options.databaseRestorePath.empty()) {
            spdlog::error("Restore requires the backup file to restore from.");
            return 1;
        }
        const auto candidate = absoluteDisplayPath(pathFromUtf8(options.databaseRestorePath));
        std::error_code error;
        if (!fs::is_regular_file(candidate, error)) {
            spdlog::error("The selected backup file does not exist.");
            return 1;
        }
        if (!backupPathIsSafe(candidate, databasePath, settings, libraries) ||
            !databaseHasNoCatalogJobs(databasePath, *settings, libraries) ||
            !takeBackup("Restore")) return 1;
        if (!CatalogDatabase::RestoreFromBackup(databasePath, candidate, settings->CatalogStorageKind)) {
            spdlog::error("The live database was not replaced. Safety backup: {}", pathToUtf8(backupPath));
            return 1;
        }
        printDatabaseRecord("databaseRestored", [&](DatabaseJsonWriter& writer) {
            writeJsonString(writer, "restoredFrom", pathToUtf8(candidate));
            writeJsonString(writer, "backupPath", pathToUtf8(backupPath));
        });
        return 0;
    }

    if (command != "relocate" && command != "prune") {
        spdlog::error("Unknown database command '{}'.", command);
        return 1;
    }
    fs::path maintenanceDatabase;
    std::shared_ptr<AppSettingsJson> maintenanceSettings;
    CatalogLibraryInfo library;
    if (!findCatalogForMaintenance(options, maintenanceDatabase, maintenanceSettings, library)) return 1;
    if (library.lifecycleState != "active") {
        spdlog::error("Restore '{}' to matching before maintaining it.", library.name);
        return 1;
    }

    if (command == "prune") {
        if (!options.preview && !takeBackup("Pruning")) return 1;
        CatalogPruneSummary summary;
        if (!CatalogDatabase::PruneLibrary(databasePath, library, options.preview, summary,
                settings->CatalogStorageKind)) return 1;
        printDatabaseRecord("catalogPrune", [&](DatabaseJsonWriter& writer) {
            writeJsonString(writer, "libraryId", library.libraryUid);
            writer.Key("preview"); writer.Bool(options.preview);
            writer.Key("files"); writer.Uint64(summary.files);
            writer.Key("albums"); writer.Uint64(summary.albums);
            writer.Key("runs"); writer.Uint64(summary.runs);
            writer.Key("generation"); writer.Uint64(summary.generation);
            if (!options.preview) writeJsonString(writer, "backupPath", pathToUtf8(backupPath));
        });
        return 0;
    }

    if (options.databaseNewRoot.empty()) {
        spdlog::error("Relocation requires the collection's new folder.");
        return 1;
    }
    const auto newRoot = absoluteDisplayPath(pathFromUtf8(options.databaseNewRoot));
    std::error_code rootError;
    const auto newKey = fs::weakly_canonical(newRoot, rootError);
    if (rootError) {
        spdlog::error("Cannot resolve the new collection folder.");
        return 1;
    }
    for (const auto& other : settings->MediaDirectoryList) {
        if (other.libraryId == library.libraryUid || other.mediaPath.empty()) continue;
        const auto otherKey = fs::weakly_canonical(pathFromUtf8(other.mediaPath));
        if (isSameOrChildPath(newKey, otherKey) || isSameOrChildPath(otherKey, newKey)) {
            spdlog::error("The new folder overlaps configured collection '{}'.", other.mediaPath);
            return 1;
        }
    }
    if (!CatalogDatabase::RelinkLibrary(databasePath, library, newRoot, settings->CatalogStorageKind)) return 1;
    std::vector<CatalogLibraryInfo> updated;
    if (!CatalogDatabase::ListLibraries(databasePath, updated, settings->CatalogStorageKind)) return 1;
    const auto relocated = std::ranges::find(updated, library.libraryUid, &CatalogLibraryInfo::libraryUid);
    printDatabaseRecord("catalogRelocated", [&](DatabaseJsonWriter& writer) {
        writeJsonString(writer, "libraryId", library.libraryUid);
        writeJsonString(writer, "previousPath", pathToUtf8(library.currentRoot));
        writeJsonString(writer, "sourcePath", pathToUtf8(relocated == updated.end() ? newRoot : relocated->currentRoot));
        writer.Key("generation"); writer.Uint64(relocated == updated.end() ? library.generation : relocated->generation);
    });
    return 0;
}

int ApplicationServiceOperations::ExportCatalogCsv(
    const CommandLineOptions& options, const fs::path& outputRoot)
{
    const auto settings = AppSettingsJson::AppSetting();
    const auto database = absoluteDisplayPath(sharedCatalogDatabasePath(*settings));
    const auto outputDirectory = absoluteDisplayPath(outputRoot / "catalog-export");
    if (options.exportLibraryIds.empty()) {
        spdlog::error("Select at least one committed catalog library ID.");
        return 1;
    }
    if (options.catalogExportFormat != "csv" && options.catalogExportFormat != "json") {
        spdlog::error("Catalog export format must be csv or json.");
        return 1;
    }
    static const std::set<std::string> validFields{
        "technical", "normalizedTags", "rawTags", "structure", "findings", "verification"
    };
    for (const auto& field : options.catalogExportFields) {
        if (!validFields.contains(field)) {
            spdlog::error("Unknown catalog export field '{}'.", field);
            return 1;
        }
    }

    std::vector<CatalogLibraryInfo> libraries;
    if (!CatalogDatabase::ListLibraries(database, libraries, settings->CatalogStorageKind)) return 1;
    std::vector<CatalogLibraryInfo> selected;
    std::set<std::string> uniqueIds;
    for (const auto& id : options.exportLibraryIds) {
        if (!uniqueIds.insert(id).second) {
            spdlog::error("Catalog library ID '{}' was selected more than once.", id);
            return 1;
        }
        const auto library = std::ranges::find(libraries, id, &CatalogLibraryInfo::libraryUid);
        if (library == libraries.end() || library->lifecycleState != "active" ||
            library->latestRunId.empty() || library->generation == 0) {
            spdlog::error("No active, committed catalog snapshot for library ID '{}'.", id);
            return 1;
        }
        selected.push_back(*library);
    }

    DirectoryContentEntryList albums;
    if (!CatalogDatabase::ReadAlbums(database, options.exportLibraryIds, albums,
            settings->CatalogStorageKind, selected, options.catalogExcludedFolders)) return 1;

    struct TrackEntry
    {
        const CatalogLibraryInfo* library{};
        const MediaRecord* record{};
        std::string relativePath;
    };
    std::vector<TrackEntry> matchingTracks;
    std::map<std::string, std::uint64_t> coverage;
    std::uint64_t scannedTrackCount = 0;
    const auto hasGroup = [](const MediaRecord& record, std::string_view group) {
        return std::ranges::find(record.extractionGroups, group) != record.extractionGroups.end();
    };
    const auto hasFinding = [&](const MediaRecord& record) {
        return std::ranges::any_of(record.findings, [&](const CatalogFinding& finding) {
            return std::ranges::find(options.catalogExportFindingCodes, finding.code) !=
                options.catalogExportFindingCodes.end();
        });
    };
    const auto equalFormat = [](std::string left, std::string right) {
        std::ranges::transform(left, left.begin(), [](unsigned char ch) {
            return static_cast<char>(std::tolower(ch));
        });
        std::ranges::transform(right, right.begin(), [](unsigned char ch) {
            return static_cast<char>(std::tolower(ch));
        });
        return left == right;
    };
    std::map<std::string, std::string> coverageGroups{
        { "technical", "G2" }, { "normalizedTags", "G3" }, { "rawTags", "G4" },
        { "structure", "G5" }, { "findings", "G6" }, { "verification", "G7" },
        { "audioAnalysis", "G8" }
    };
    const auto csvText = [](std::string value) {
        auto first = value.begin();
        while (first != value.end() && std::isspace(static_cast<unsigned char>(*first)) != 0) {
            ++first;
        }
        if (first != value.end() && (*first == '=' || *first == '+' || *first == '-' || *first == '@')) {
            value.insert(value.begin(), '\'');
        }
        if (value == "\\N") value.insert(value.begin(), '\\');
        if (value == "\\N") value.insert(value.begin(), '\\');
        return value;
    };
    const auto csvField = [&](std::string value, bool text = true) {
        if (text) value = csvText(std::move(value));
        std::string result;
        result.reserve(value.size() + 2);
        result.push_back('"');
        for (const char ch : value) {
            if (ch == '"') result.push_back('"');
            result.push_back(ch);
        }
        result.push_back('"');
        return result;
    };
    const auto csvRow = [&](std::ostream& stream, const std::vector<std::string>& values) {
        for (std::size_t index = 0; index < values.size(); ++index) {
            if (index != 0) stream.put(',');
            stream << csvField(values[index]);
        }
        stream.put('\n');
    };
    const auto optionalNumber = [](const auto& value) {
        return value ? std::to_string(*value) : std::string("\\N");
    };
    const auto optionalDouble = [](const std::optional<double>& value) {
        if (!value) return std::string("\\N");
        std::ostringstream stream;
        stream << std::setprecision(std::numeric_limits<double>::max_digits10) << *value;
        return stream.str();
    };
    const auto projectedRecord = [&](const TrackEntry& entry) {
        rapidjson::Document complete;
        const auto serialized = SerializeMediaRecord(*entry.record);
        complete.Parse(serialized.c_str(), serialized.size());
        if (complete.HasParseError() || !complete.IsObject()) {
            throw std::runtime_error("Cannot serialize a committed catalog record for export.");
        }
        rapidjson::Document projection;
        projection.SetObject();
        auto& allocator = projection.GetAllocator();
        const auto copyMember = [&](const char* name) {
            const auto member = complete.FindMember(name);
            if (member != complete.MemberEnd()) {
                rapidjson::Value key(name, allocator);
                rapidjson::Value value;
                value.CopyFrom(member->value, allocator);
                projection.AddMember(key, value, allocator);
            }
        };
        copyMember("schemaVersion");
        copyMember("metadataInventoryVersion");
        copyMember("extractionGroups");
        copyMember("file");
        auto file = projection.FindMember("file");
        if (file != projection.MemberEnd()) {
            auto path = file->value.FindMember("relativePath");
            if (path != file->value.MemberEnd()) {
                path->value.SetString(entry.relativePath.data(),
                    static_cast<rapidjson::SizeType>(entry.relativePath.size()), allocator);
            }
        }
        if (options.catalogExportFields.contains("technical")) copyMember("technical");
        if (options.catalogExportFields.contains("normalizedTags")) copyMember("tags");
        if (options.catalogExportFields.contains("rawTags")) copyMember("rawTags");
        if (options.catalogExportFields.contains("structure")) {
            copyMember("pictures");
            copyMember("chapters");
        }
        if (options.catalogExportFields.contains("findings")) copyMember("findings");
        if (options.catalogExportFields.contains("verification")) {
            copyMember("integrity");
            copyMember("support");
            copyMember("audioAnalysis");
        }
        return projection;
    };
    const auto stringifyJson = [](const rapidjson::Value& value) {
        rapidjson::StringBuffer buffer;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
        value.Accept(writer);
        return std::string(buffer.GetString(), buffer.GetSize());
    };
    const auto makeTrackJson = [&](const TrackEntry& entry) {
        auto record = projectedRecord(entry);
        rapidjson::Document wrapper;
        wrapper.SetObject();
        auto& allocator = wrapper.GetAllocator();
        wrapper.AddMember("libraryId",
            rapidjson::Value(entry.library->libraryUid.data(),
                static_cast<rapidjson::SizeType>(entry.library->libraryUid.size()), allocator), allocator);
        wrapper.AddMember("libraryName",
            rapidjson::Value(entry.library->name.data(),
                static_cast<rapidjson::SizeType>(entry.library->name.size()), allocator), allocator);
        wrapper.AddMember("catalogRunId",
            rapidjson::Value(entry.library->latestRunId.data(),
                static_cast<rapidjson::SizeType>(entry.library->latestRunId.size()), allocator), allocator);
        wrapper.AddMember("catalogGeneration", rapidjson::Value(entry.library->generation), allocator);
        rapidjson::Value recordValue;
        recordValue.CopyFrom(record, allocator);
        wrapper.AddMember("record", recordValue, allocator);
        return wrapper;
    };

    for (const auto& album : albums) {
        const auto library = std::ranges::find(selected, album.catalogLibraryId,
            &CatalogLibraryInfo::libraryUid);
        if (library == selected.end() || album.catalogRelativePath.empty()) {
            spdlog::error("Catalog snapshot contains an album outside the selected libraries.");
            return 1;
        }
        const auto albumRelative = album.catalogRelativePath;
        if (albumRelative.is_absolute() ||
            std::ranges::any_of(albumRelative, [](const auto& component) { return component == ".."; })) {
            spdlog::error("Catalog snapshot contains an unsafe library-relative album path.");
            return 1;
        }
        for (const auto& track : album.trackList) {
            if (!track.catalogRecord) {
                spdlog::error("Catalog snapshot contains a track without a committed metadata record.");
                return 1;
            }
            const auto& record = *track.catalogRecord;
            auto libraryRelativePath = (albumRelative /
                pathFromUtf8(record.relativePath)).lexically_normal();
            if (libraryRelativePath.is_absolute() ||
                std::ranges::any_of(libraryRelativePath, [](const auto& component) {
                    return component == "..";
                })) {
                spdlog::error("Catalog snapshot contains an unsafe library-relative track path.");
                return 1;
            }
            auto trackRelativePath = pathToUtf8(libraryRelativePath);
            std::ranges::replace(trackRelativePath, '\\', '/');
            ++scannedTrackCount;
            if (!equalFormat(options.catalogExportAudioFormat, "all") &&
                !equalFormat(record.format, options.catalogExportAudioFormat)) continue;
            if (!options.catalogExportFindingCodes.empty() &&
                (!hasGroup(record, "G6") || !hasFinding(record))) continue;
            matchingTracks.push_back({ &*library, &record, std::move(trackRelativePath) });
            for (const auto& [field, group] : coverageGroups) {
                if (hasGroup(record, group)) ++coverage[field];
            }
        }
    }
    if (options.preview) {
        rapidjson::StringBuffer buffer;
        rapidjson::PrettyWriter<rapidjson::StringBuffer> writer(buffer);
        writer.StartObject();
        writer.Key("matchingTrackCount"); writer.Uint64(matchingTracks.size());
        writer.Key("scannedTrackCount"); writer.Uint64(scannedTrackCount);
        writer.Key("sampleTracks"); writer.StartArray();
        const auto sampleCount = std::min<std::size_t>(matchingTracks.size(), 10);
        for (std::size_t index = 0; index < sampleCount; ++index) {
            auto sample = makeTrackJson(matchingTracks[index]);
            sample.Accept(writer);
        }
        writer.EndArray();
        writer.Key("extractionCoverage"); writer.StartObject();
        for (const auto& [field, group] : coverageGroups) {
            writer.Key(field.c_str()); writer.StartObject();
            writer.Key("availableTracks"); writer.Uint64(coverage[field]);
            writer.Key("unavailableTracks"); writer.Uint64(matchingTracks.size() - coverage[field]);
            writer.EndObject();
        }
        writer.EndObject();
        writer.EndObject();
        std::cout.write(buffer.GetString(), static_cast<std::streamsize>(buffer.GetSize()));
        std::cout.put('\n');
        return std::cout ? 0 : 1;
    }

    std::error_code ec;
    const auto outputKey = fs::weakly_canonical(outputDirectory, ec);
    if (ec) {
        spdlog::error("Cannot resolve catalog export destination '{}': {}",
            pathToUtf8(outputDirectory), ec.message());
        return 1;
    }
    const auto databaseKey = fs::weakly_canonical(database, ec);
    if (ec || isSameOrChildPath(databaseKey, outputKey) || isSameOrChildPath(outputKey, databaseKey)) {
        spdlog::error("Catalog export destination must not overlap the live SQLite catalog.");
        return 1;
    }
    for (const auto& library : libraries) {
        if (library.currentRoot.empty()) continue;
        const auto sourceKey = fs::weakly_canonical(library.currentRoot, ec);
        if (ec || isSameOrChildPath(outputKey, sourceKey) || isSameOrChildPath(sourceKey, outputKey)) {
            spdlog::error("Catalog export destination must not overlap source library '{}'.",
                library.libraryUid);
            return 1;
        }
    }
    for (const auto& library : settings->MediaDirectoryList) {
        if (library.mediaPath.empty()) continue;
        const auto sourceKey = fs::weakly_canonical(pathFromUtf8(library.mediaPath), ec);
        if (ec || isSameOrChildPath(outputKey, sourceKey) || isSameOrChildPath(sourceKey, outputKey)) {
            spdlog::error("Catalog export destination must not overlap configured source library '{}'.",
                pathToUtf8(pathFromUtf8(library.mediaPath)));
            return 1;
        }
    }

    std::vector<std::string> outputNames;
    if (options.catalogExportFormat == "json") {
        outputNames.push_back("catalog.json");
    } else {
        outputNames.push_back("tracks.csv");
        if (options.catalogExportFields.contains("normalizedTags") ||
            options.catalogExportFields.contains("rawTags")) outputNames.push_back("tags.csv");
        if (options.catalogExportFields.contains("structure")) outputNames.push_back("structure.csv");
        if (options.catalogExportFields.contains("findings")) outputNames.push_back("findings.csv");
        if (options.catalogExportFields.contains("verification")) outputNames.push_back("verification.csv");
        outputNames.push_back("manifest.json");
    }
    bool outputCreated = false;
    if (!fs::exists(outputDirectory, ec)) {
        if (ec || !fs::create_directories(outputDirectory, ec) || ec) {
            spdlog::error("Cannot create catalog export destination '{}': {}",
                pathToUtf8(outputDirectory), ec.message());
            return 1;
        }
        outputCreated = true;
    } else if (!fs::is_directory(outputDirectory, ec) || ec) {
        spdlog::error("Catalog export destination is not a directory: '{}'.",
            pathToUtf8(outputDirectory));
        return 1;
    }
    for (const auto& name : outputNames) {
        if (fs::exists(outputDirectory / name, ec) || ec) {
            spdlog::error("Catalog export refuses to overwrite '{}'.",
                pathToUtf8(outputDirectory / name));
            if (outputCreated) fs::remove(outputDirectory, ec);
            return 1;
        }
    }
    const auto stagingDirectory = outputDirectory /
        (".stage-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!fs::create_directory(stagingDirectory, ec) || ec) {
        spdlog::error("Cannot create catalog export staging directory: {}",
            ec ? ec.message() : "destination already exists");
        if (outputCreated) fs::remove(outputDirectory, ec);
        return 1;
    }
    const auto cleanup = [&] {
        std::error_code cleanupError;
        fs::remove_all(stagingDirectory, cleanupError);
        if (cleanupError) spdlog::warn("Cannot clean catalog export staging directory: {}",
            cleanupError.message());
        if (outputCreated) {
            fs::remove(outputDirectory, cleanupError);
            if (cleanupError && cleanupError != std::errc::directory_not_empty) {
                spdlog::warn("Cannot clean empty catalog export destination: {}",
                    cleanupError.message());
            }
        }
    };
    std::vector<std::pair<fs::path, fs::path>> outputs;
    std::vector<fs::path> installed;
    const auto writeJsonFile = [&](const fs::path& filePath, const auto& writeContent) {
        std::ofstream stream(filePath, std::ios::binary);
        if (!stream) return false;
        writeContent(stream);
        stream.put('\n');
        stream.flush();
        return static_cast<bool>(stream);
    };
    if (options.catalogExportFormat == "json") {
        const auto staged = stagingDirectory / "catalog.json";
        const bool written = writeJsonFile(staged, [&](std::ostream& stream) {
            rapidjson::StringBuffer buffer;
            rapidjson::PrettyWriter<rapidjson::StringBuffer> writer(buffer);
            writer.StartObject();
            writer.Key("schemaVersion"); writer.Int(1);
            writer.Key("createdUtc"); writeJsonString(writer, Jobs::NowUtc());
            writer.Key("snapshotKind"); writer.String("committed-sqlite-catalog");
            writer.Key("nullValue"); writer.String("\\N");
            writer.Key("spreadsheetFormulaSafety");
            writer.String("Text beginning (after whitespace) with =, +, -, or @ is prefixed with an apostrophe.");
            writer.Key("selectedFields"); writer.StartArray();
            for (const auto& field : options.catalogExportFields) writeJsonString(writer, field);
            writer.EndArray();
            writer.Key("libraries"); writer.StartArray();
            for (const auto& library : selected) {
                writer.StartObject();
                writer.Key("libraryId"); writeJsonString(writer, library.libraryUid);
                writer.Key("name"); writeJsonString(writer, library.name);
                writer.Key("catalogRunId"); writeJsonString(writer, library.latestRunId);
                writer.Key("catalogCommittedUtc"); writeJsonString(writer, library.latestRunUtc);
                writer.Key("generation"); writer.Uint64(library.generation);
                writeLibraryFolderExclusions(writer, options.catalogExcludedFolders, library.libraryUid);
                writer.EndObject();
            }
            writer.EndArray();
            writer.Key("tracks"); writer.StartArray();
            for (const auto& track : matchingTracks) {
                auto item = makeTrackJson(track);
                item.Accept(writer);
            }
            writer.EndArray();
            writer.EndObject();
            stream.write(buffer.GetString(), static_cast<std::streamsize>(buffer.GetSize()));
        });
        if (!written) {
            spdlog::error("Cannot write staged catalog JSON export.");
            cleanup();
            return 1;
        }
        outputs.emplace_back(staged, outputDirectory / "catalog.json");
    } else {
        std::vector<std::string> headers{ "library_id", "library_name", "catalog_run_id",
            "catalog_generation", "relative_path", "size_bytes", "format" };
        if (options.catalogExportFields.contains("technical")) {
            const std::vector<std::string> technicalHeaders{ "duration_seconds", "bit_rate_kbps",
                "sample_rate_hz", "channels", "declared_bits_per_sample", "total_samples" };
            headers.insert(headers.end(), technicalHeaders.begin(), technicalHeaders.end());
        }
        if (options.catalogExportFields.contains("verification")) {
            headers.insert(headers.end(), { "integrity_status", "analysis_status" });
        }
        const auto trackStage = stagingDirectory / "tracks.csv";
        {
            std::ofstream stream(trackStage, std::ios::binary);
            if (!stream) {
                spdlog::error("Cannot create staged catalog track CSV.");
                cleanup();
                return 1;
            }
            csvRow(stream, headers);
            for (const auto& entry : matchingTracks) {
                const auto& record = *entry.record;
                std::vector<std::string> row{ entry.library->libraryUid, entry.library->name,
                    entry.library->latestRunId, std::to_string(entry.library->generation),
                    entry.relativePath, std::to_string(record.sizeBytes), record.format };
                if (options.catalogExportFields.contains("technical")) {
                    row.insert(row.end(), { optionalDouble(record.durationSeconds),
                        optionalNumber(record.bitRateKbps), optionalNumber(record.sampleRateHz),
                        optionalNumber(record.channels), optionalNumber(record.declaredBitsPerSample),
                        optionalNumber(record.totalSamples) });
                }
                if (options.catalogExportFields.contains("verification")) {
                    row.insert(row.end(), { record.integrity.status, record.analysisStatus });
                }
                csvRow(stream, row);
            }
            if (!stream) {
                spdlog::error("Cannot write staged catalog track CSV.");
                cleanup();
                return 1;
            }
        }
        outputs.emplace_back(trackStage, outputDirectory / "tracks.csv");
        if (std::ranges::find(outputNames, "tags.csv") != outputNames.end()) {
            const auto staged = stagingDirectory / "tags.csv";
            std::ofstream stream(staged, std::ios::binary);
            if (!stream) {
                spdlog::error("Cannot create staged catalog tag CSV.");
                cleanup();
                return 1;
            }
            csvRow(stream, { "library_id", "relative_path", "kind", "scope", "key", "ordinal", "value" });
            for (const auto& entry : matchingTracks) {
                const auto& record = *entry.record;
                if (options.catalogExportFields.contains("normalizedTags")) {
                    for (const auto& [key, values] : record.tags) {
                        for (std::size_t index = 0; index < values.size(); ++index) {
                            csvRow(stream, { entry.library->libraryUid, entry.relativePath, "normalized",
                                "", key, std::to_string(index), values[index] });
                        }
                    }
                }
                if (options.catalogExportFields.contains("rawTags")) {
                    for (const auto& tag : record.rawTags) {
                        csvRow(stream, { entry.library->libraryUid, entry.relativePath, "raw",
                            tag.scope, tag.key, std::to_string(tag.ordinal), tag.value });
                    }
                }
            }
            stream.flush();
            if (!stream) {
                spdlog::error("Cannot write staged catalog tag CSV.");
                cleanup();
                return 1;
            }
            outputs.emplace_back(staged, outputDirectory / "tags.csv");
        }
        if (std::ranges::find(outputNames, "structure.csv") != outputNames.end()) {
            const auto staged = stagingDirectory / "structure.csv";
            std::ofstream stream(staged, std::ios::binary);
            if (!stream) {
                spdlog::error("Cannot create staged catalog structure CSV.");
                cleanup();
                return 1;
            }
            csvRow(stream, { "library_id", "relative_path", "kind", "ordinal", "data_json" });
            for (const auto& entry : matchingTracks) {
                auto complete = rapidjson::Document{};
                const auto serialized = SerializeMediaRecord(*entry.record);
                complete.Parse(serialized.c_str(), serialized.size());
                if (complete.HasParseError()) {
                    spdlog::error("Cannot serialize a committed record for catalog structure CSV.");
                    cleanup();
                    return 1;
                }
                for (const auto* key : { "pictures", "chapters" }) {
                    const auto member = complete.FindMember(key);
                    if (member == complete.MemberEnd()) continue;
                    for (rapidjson::SizeType index = 0; index < member->value.Size(); ++index) {
                        csvRow(stream, { entry.library->libraryUid, entry.relativePath, key,
                            std::to_string(index), stringifyJson(member->value[index]) });
                    }
                }
            }
            stream.flush();
            if (!stream) {
                spdlog::error("Cannot write staged catalog structure CSV.");
                cleanup();
                return 1;
            }
            outputs.emplace_back(staged, outputDirectory / "structure.csv");
        }
        if (std::ranges::find(outputNames, "findings.csv") != outputNames.end()) {
            const auto staged = stagingDirectory / "findings.csv";
            std::ofstream stream(staged, std::ios::binary);
            if (!stream) {
                spdlog::error("Cannot create staged catalog findings CSV.");
                cleanup();
                return 1;
            }
            csvRow(stream, { "library_id", "relative_path", "code", "severity", "confidence", "evidence" });
            for (const auto& entry : matchingTracks) {
                for (const auto& finding : entry.record->findings) {
                    csvRow(stream, { entry.library->libraryUid, entry.relativePath, finding.code,
                        finding.severity, finding.confidence, finding.evidence });
                }
            }
            stream.flush();
            if (!stream) {
                spdlog::error("Cannot write staged catalog findings CSV.");
                cleanup();
                return 1;
            }
            outputs.emplace_back(staged, outputDirectory / "findings.csv");
        }
        if (std::ranges::find(outputNames, "verification.csv") != outputNames.end()) {
            const auto staged = stagingDirectory / "verification.csv";
            std::ofstream stream(staged, std::ios::binary);
            if (!stream) {
                spdlog::error("Cannot create staged catalog verification CSV.");
                cleanup();
                return 1;
            }
            csvRow(stream, { "library_id", "relative_path", "integrity_json", "audio_analysis_json", "support_json" });
            for (const auto& entry : matchingTracks) {
                auto complete = rapidjson::Document{};
                const auto serialized = SerializeMediaRecord(*entry.record);
                complete.Parse(serialized.c_str(), serialized.size());
                if (complete.HasParseError()) {
                    spdlog::error("Cannot serialize a committed record for catalog verification CSV.");
                    cleanup();
                    return 1;
                }
                csvRow(stream, { entry.library->libraryUid, entry.relativePath,
                    stringifyJson(complete["integrity"]), stringifyJson(complete["audioAnalysis"]),
                    stringifyJson(complete["support"]) });
            }
            stream.flush();
            if (!stream) {
                spdlog::error("Cannot write staged catalog verification CSV.");
                cleanup();
                return 1;
            }
            outputs.emplace_back(staged, outputDirectory / "verification.csv");
        }
        const auto manifestPath = stagingDirectory / "manifest.json";
        const bool manifestWritten = writeJsonFile(manifestPath, [&](std::ostream& stream) {
            rapidjson::StringBuffer buffer;
            rapidjson::PrettyWriter<rapidjson::StringBuffer> writer(buffer);
            writer.StartObject();
            writer.Key("schemaVersion"); writer.Int(2);
            writer.Key("createdUtc"); writeJsonString(writer, Jobs::NowUtc());
            writer.Key("snapshotKind"); writer.String("committed-sqlite-catalog");
            writer.Key("selectedFields"); writer.StartArray();
            for (const auto& field : options.catalogExportFields) writeJsonString(writer, field);
            writer.EndArray();
            writer.Key("audioFormat"); writeJsonString(writer, options.catalogExportAudioFormat);
            writer.Key("findingCodes"); writer.StartArray();
            for (const auto& code : options.catalogExportFindingCodes) writeJsonString(writer, code);
            writer.EndArray();
            writer.Key("trackCount"); writer.Uint64(matchingTracks.size());
            writer.Key("files"); writer.StartArray();
            for (const auto& name : outputNames) {
                if (name != "manifest.json") writeJsonString(writer, name);
            }
            writer.EndArray();
            writer.Key("libraries"); writer.StartArray();
            for (const auto& library : selected) {
                writer.StartObject();
                writer.Key("libraryId"); writeJsonString(writer, library.libraryUid);
                writer.Key("name"); writeJsonString(writer, library.name);
                writer.Key("catalogRunId"); writeJsonString(writer, library.latestRunId);
                writer.Key("catalogCommittedUtc"); writeJsonString(writer, library.latestRunUtc);
                writer.Key("generation"); writer.Uint64(library.generation);
                writeLibraryFolderExclusions(writer, options.catalogExcludedFolders, library.libraryUid);
                writer.EndObject();
            }
            writer.EndArray();
            writer.EndObject();
            stream.write(buffer.GetString(), static_cast<std::streamsize>(buffer.GetSize()));
        });
        if (!manifestWritten) {
            spdlog::error("Cannot write staged catalog export manifest.");
            cleanup();
            return 1;
        }
        outputs.emplace_back(manifestPath, outputDirectory / "manifest.json");
    }

    for (const auto& [staged, destination] : outputs) {
        fs::create_hard_link(staged, destination, ec);
        if (ec) {
            spdlog::error("Cannot install catalog export '{}': {}", pathToUtf8(destination), ec.message());
            for (const auto& path : installed) {
                std::error_code removeError;
                fs::remove(path, removeError);
                if (removeError) spdlog::error("Cannot roll back catalog export '{}': {}",
                    pathToUtf8(path), removeError.message());
            }
            cleanup();
            return 1;
        }
        installed.push_back(destination);
    }
    cleanup();
    std::cout << "Catalog " << options.catalogExportFormat
        << " export completed from committed SQLite snapshots.\n";
    for (const auto& [staged, destination] : outputs) {
        (void)staged;
        std::cout << "  " << pathToUtf8(destination) << '\n';
    }
    return 0;
}

int ApplicationServiceOperations::FindCatalogDuplicates(const CommandLineOptions& options,
    const fs::path& outputRoot)
{
    const auto settings = AppSettingsJson::AppSetting();
    const auto database = absoluteDisplayPath(sharedCatalogDatabasePath(*settings));
    std::vector<CatalogLibraryInfo> inventory;
    if (!CatalogDatabase::ListLibraries(database, inventory, settings->CatalogStorageKind)) return 1;
    std::vector<CatalogLibraryInfo> selected;
    DuplicateReview::Options review{outputRoot, {}};
    std::set<std::string> seen;
    for (const auto& uid : options.duplicateLibraryIds) {
        if (!seen.insert(uid).second) {
            spdlog::error("Catalog library ID '{}' was selected more than once.", uid);
            return 1;
        }
        const auto entry = std::ranges::find(inventory, uid, &CatalogLibraryInfo::libraryUid);
        if (entry == inventory.end() || entry->lifecycleState != "active" ||
            entry->latestRunId.empty()) {
            spdlog::error("No active, committed catalog for library ID '{}'.", uid);
            return 1;
        }
        const auto configured = std::ranges::find(settings->MediaDirectoryList, uid, &MediaDirectoryElement::libraryId);
        if (configured != settings->MediaDirectoryList.end() &&
            normalizedCatalogPath(fs::weakly_canonical(pathFromUtf8(configured->mediaPath))) !=
                normalizedCatalogPath(entry->currentRoot)) {
            spdlog::error("Configured root for '{}' has changed; relink the catalog before matching.", uid);
            return 1;
        }
        if (!fs::is_directory(entry->currentRoot)) {
            spdlog::error("Source root for '{}' is unavailable.", uid);
            return 1;
        }
        review.libraryRoots.push_back(entry->currentRoot);
        selected.push_back(*entry);
    }
    for (std::size_t i = 0; i < selected.size(); ++i) {
        for (std::size_t j = i + 1; j < selected.size(); ++j) {
            std::error_code leftError, rightError;
            const auto left = fs::weakly_canonical(selected[i].currentRoot, leftError);
            const auto right = fs::weakly_canonical(selected[j].currentRoot, rightError);
            if (leftError || rightError ||
                isSameOrChildPath(left, right) || isSameOrChildPath(right, left)) {
                spdlog::error("Selected catalog roots overlap or cannot be resolved: '{}' and '{}'. "
                    "Select non-overlapping collections.", selected[i].libraryUid, selected[j].libraryUid);
                return 1;
            }
        }
    }
    const auto report = options.reportPath.empty() ? fs::path{} : absoluteDisplayPath(pathFromUtf8(options.reportPath));
    const auto quarantine = options.duplicateQuarantinePaths.empty() ? fs::path{} :
        fs::weakly_canonical(OutputLayout::Quarantine(absoluteDisplayPath(outputRoot)));
    const auto reportKey = report.empty() ? fs::path{} : fs::weakly_canonical(report);
    const auto unsafe = [&](const fs::path& root) {
        return (!reportKey.empty() && isSameOrChildPath(reportKey, root)) ||
            (!quarantine.empty() && (isSameOrChildPath(quarantine, root) || isSameOrChildPath(root, quarantine)));
    };
    if (std::ranges::any_of(inventory, [&](const auto& item) { return unsafe(item.currentRoot); }) ||
        std::ranges::any_of(settings->MediaDirectoryList, [&](const auto& item) {
            return !item.mediaPath.empty() && unsafe(fs::weakly_canonical(pathFromUtf8(item.mediaPath)));
        })) {
        spdlog::error("Duplicate report or quarantine destination overlaps a source library.");
        return 1;
    }
    std::vector<std::string> ids(seen.begin(), seen.end());
    DirectoryContentEntryList albums;
    if (!CatalogDatabase::ReadAlbums(database, ids, albums, settings->CatalogStorageKind, selected,
            options.catalogExcludedFolders)) return 1;
    std::vector<fs::path> paths;
    for (const auto& path : options.duplicateQuarantinePaths) paths.push_back(pathFromUtf8(path));
    return ProcessCatalogDuplicateAlbums(albums, paths.empty() && options.openDuplicateFolders, nullptr,
        paths.empty() ? nullptr : &review, report, paths.empty() ? nullptr : &paths, selected, database,
        options.catalogExcludedFolders);
}

int ApplicationServiceOperations::FindCatalogTrackDuplicates(const CommandLineOptions& options)
{
    const auto settings = AppSettingsJson::AppSetting();
    const auto database = absoluteDisplayPath(sharedCatalogDatabasePath(*settings));
    const auto report = absoluteDisplayPath(pathFromUtf8(options.reportPath));
    if (options.trackDuplicateLibraryIds.empty() || options.reportPath.empty()) {
        spdlog::error("Track duplicate reporting requires selected catalog IDs and a report path.");
        return 1;
    }

    std::vector<CatalogLibraryInfo> inventory;
    if (!CatalogDatabase::ListLibraries(database, inventory, settings->CatalogStorageKind)) return 1;
    std::vector<CatalogLibraryInfo> selected;
    std::set<std::string> seen;
    for (const auto& id : options.trackDuplicateLibraryIds) {
        if (!seen.insert(id).second) {
            spdlog::error("Catalog library ID '{}' was selected more than once.", id);
            return 1;
        }
        const auto library = std::ranges::find(inventory, id, &CatalogLibraryInfo::libraryUid);
        if (library == inventory.end() || library->lifecycleState != "active" ||
            library->latestRunId.empty() || library->generation == 0) {
            spdlog::error("No active, committed catalog snapshot for library ID '{}'.", id);
            return 1;
        }
        selected.push_back(*library);
    }
    for (std::size_t i = 0; i < selected.size(); ++i) {
        for (std::size_t j = i + 1; j < selected.size(); ++j) {
            std::error_code leftError, rightError;
            const auto left = fs::weakly_canonical(selected[i].currentRoot, leftError);
            const auto right = fs::weakly_canonical(selected[j].currentRoot, rightError);
            if (leftError || rightError ||
                isSameOrChildPath(left, right) || isSameOrChildPath(right, left)) {
                spdlog::error("Selected catalog roots overlap or cannot be resolved: '{}' and '{}'. "
                    "Select non-overlapping collections.", selected[i].libraryUid, selected[j].libraryUid);
                return 1;
            }
        }
    }

    std::error_code ec;
    const auto reportKey = fs::weakly_canonical(report, ec);
    if (ec) {
        spdlog::error("Cannot resolve track duplicate report path '{}': {}",
            pathToUtf8(report), ec.message());
        return 1;
    }
    const auto databaseKey = fs::weakly_canonical(database, ec);
    if (ec || isSameOrChildPath(reportKey, databaseKey) || isSameOrChildPath(databaseKey, reportKey)) {
        spdlog::error("Track duplicate report destination must not overlap the live SQLite catalog.");
        return 1;
    }
    for (const auto& library : inventory) {
        if (library.currentRoot.empty()) continue;
        const auto root = fs::weakly_canonical(library.currentRoot, ec);
        if (ec || isSameOrChildPath(reportKey, root) || isSameOrChildPath(root, reportKey)) {
            spdlog::error("Track duplicate report destination must not overlap source library '{}'.",
                library.libraryUid);
            return 1;
        }
    }
    for (const auto& library : settings->MediaDirectoryList) {
        if (library.mediaPath.empty()) continue;
        const auto root = fs::weakly_canonical(pathFromUtf8(library.mediaPath), ec);
        if (ec || isSameOrChildPath(reportKey, root) || isSameOrChildPath(root, reportKey)) {
            spdlog::error("Track duplicate report destination must not overlap configured source library '{}'.",
                pathToUtf8(pathFromUtf8(library.mediaPath)));
            return 1;
        }
    }
    if (fs::exists(report, ec) || ec) {
        spdlog::error("Track duplicate report already exists or cannot be checked: '{}'.",
            pathToUtf8(report));
        return 1;
    }

    DirectoryContentEntryList albums;
    if (!CatalogDatabase::ReadAlbums(database, options.trackDuplicateLibraryIds,
            albums, settings->CatalogStorageKind, selected, options.catalogExcludedFolders)) return 1;

    struct TrackFile
    {
        std::string libraryId;
        std::string relativePath;
        std::string albumRelativePath;
        std::optional<std::string> fileSha256;
        std::optional<std::string> pcmSha256;
    };
    struct DuplicateGroup
    {
        std::string equality;
        std::string scope;
        std::string hash;
        std::vector<TrackFile> files;
    };
    const auto isSha256 = [](const std::string& value) {
        return value.size() == 64 && std::ranges::all_of(value, [](unsigned char ch) {
            return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
        });
    };
    const auto portablePath = [](fs::path path) {
        auto value = pathToUtf8(path.lexically_normal());
        std::ranges::replace(value, '\\', '/');
        return value;
    };
    std::vector<TrackFile> files;
    std::map<std::string, std::uint64_t> tracksByLibrary;
    std::map<std::string, std::uint64_t> fileHashesByLibrary;
    std::map<std::string, std::uint64_t> pcmHashesByLibrary;
    std::map<std::string, std::uint64_t> insufficientByLibrary;
    for (const auto& album : albums) {
        const auto library = std::ranges::find(selected, album.catalogLibraryId,
            &CatalogLibraryInfo::libraryUid);
        if (library == selected.end() || album.catalogRelativePath.empty()) {
            spdlog::error("Catalog snapshot contains an album outside the selected libraries.");
            return 1;
        }
        const auto albumRelative = album.catalogRelativePath;
        if (albumRelative.is_absolute() ||
            std::ranges::any_of(albumRelative, [](const auto& component) { return component == ".."; })) {
            spdlog::error("Catalog snapshot contains an unsafe library-relative album path.");
            return 1;
        }
        const auto albumRelativeText = portablePath(albumRelative);
        for (const auto& track : album.trackList) {
            if (!track.catalogRecord) {
                spdlog::error("Catalog snapshot contains a track without a committed metadata record.");
                return 1;
            }
            const auto& record = *track.catalogRecord;
            const auto recordPath = pathFromUtf8(record.relativePath);
            auto relativePath = (albumRelative / recordPath).lexically_normal();
            if (recordPath.empty() || recordPath.is_absolute() ||
                std::ranges::any_of(relativePath, [](const auto& component) {
                    return component == "..";
                })) {
                spdlog::error("Catalog snapshot contains an unsafe library-relative track path.");
                return 1;
            }
            TrackFile item{
                library->libraryUid,
                portablePath(relativePath),
                albumRelativeText,
                record.integrity.fileSha256,
                record.decodeSupport == "verified" ? record.integrity.pcmSha256 : std::nullopt
            };
            if (item.fileSha256 && !isSha256(*item.fileSha256)) {
                spdlog::error("Catalog snapshot contains an invalid whole-file SHA-256 for '{}'.",
                    item.relativePath);
                return 1;
            }
            if (item.pcmSha256 && !isSha256(*item.pcmSha256)) {
                spdlog::error("Catalog snapshot contains an invalid decoded-PCM SHA-256 for '{}'.",
                    item.relativePath);
                return 1;
            }
            ++tracksByLibrary[item.libraryId];
            if (item.fileSha256) ++fileHashesByLibrary[item.libraryId];
            if (item.pcmSha256) ++pcmHashesByLibrary[item.libraryId];
            if (!item.fileSha256 && !item.pcmSha256) ++insufficientByLibrary[item.libraryId];
            files.push_back(std::move(item));
        }
    }

    std::vector<DuplicateGroup> groups;
    const auto addGroups = [&](const auto& hashSelector, const char* equality) {
        std::map<std::string, std::vector<const TrackFile*>> buckets;
        for (const auto& file : files) {
            const auto& hash = hashSelector(file);
            if (hash) buckets[*hash].push_back(&file);
        }
        for (const auto& [hash, bucket] : buckets) {
            if (bucket.size() < 2) continue;
            std::map<std::string, std::vector<const TrackFile*>> byAlbum;
            for (const auto* file : bucket) {
                byAlbum[file->libraryId + '\n' + file->albumRelativePath].push_back(file);
            }
            for (const auto& [album, matches] : byAlbum) {
                (void)album;
                if (matches.size() < 2) continue;
                DuplicateGroup group{ equality, "within-album", hash, {} };
                for (const auto* file : matches) group.files.push_back(*file);
                groups.push_back(std::move(group));
            }
            if (byAlbum.size() > 1) {
                DuplicateGroup group{ equality, "across-albums", hash, {} };
                for (const auto* file : bucket) group.files.push_back(*file);
                groups.push_back(std::move(group));
            }
        }
    };
    addGroups([](const TrackFile& file) -> const std::optional<std::string>& {
        return file.fileSha256;
    }, "byte-identical");
    addGroups([](const TrackFile& file) -> const std::optional<std::string>& {
        return file.pcmSha256;
    }, "decoded-pcm-identical");

    rapidjson::StringBuffer buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    writer.StartObject();
    writer.Key("schemaVersion"); writer.Int(1);
    writer.Key("createdUtc"); writer.String(Jobs::NowUtc().c_str());
    writer.Key("status"); writer.String("completed");
    writer.Key("evidencePolicy");
    writer.String("Only stored whole-file SHA-256 and stored decoded-PCM SHA-256 with decodeSupport=verified are compared; no audio is reopened or decoded.");
    writer.Key("libraries"); writer.StartArray();
    for (const auto& library : selected) {
        writer.StartObject();
        writer.Key("libraryId"); writer.String(library.libraryUid.c_str());
        writer.Key("name"); writer.String(library.name.c_str());
        writer.Key("catalogRunId"); writer.String(library.latestRunId.c_str());
        writer.Key("catalogCommittedUtc"); writer.String(library.latestRunUtc.c_str());
        writer.Key("generation"); writer.Uint64(library.generation);
        writeLibraryFolderExclusions(writer, options.catalogExcludedFolders, library.libraryUid);
        writer.Key("tracks"); writer.Uint64(tracksByLibrary[library.libraryUid]);
        writer.Key("tracksWithWholeFileHash"); writer.Uint64(fileHashesByLibrary[library.libraryUid]);
        writer.Key("tracksWithVerifiedPcmHash"); writer.Uint64(pcmHashesByLibrary[library.libraryUid]);
        writer.Key("tracksWithInsufficientEvidence"); writer.Uint64(insufficientByLibrary[library.libraryUid]);
        writer.EndObject();
    }
    writer.EndArray();
    writer.Key("groups"); writer.StartArray();
    for (const auto& group : groups) {
        writer.StartObject();
        writer.Key("equality"); writer.String(group.equality.c_str());
        writer.Key("scope"); writer.String(group.scope.c_str());
        writer.Key("sha256"); writer.String(group.hash.c_str());
        writer.Key("files"); writer.StartArray();
        for (const auto& file : group.files) {
            writer.StartObject();
            writer.Key("libraryId"); writer.String(file.libraryId.c_str());
            writer.Key("relativePath"); writer.String(file.relativePath.c_str());
            writer.Key("albumRelativePath"); writer.String(file.albumRelativePath.c_str());
            if (file.fileSha256) {
                writer.Key("fileSha256"); writer.String(file.fileSha256->c_str());
            }
            if (file.pcmSha256) {
                writer.Key("pcmSha256"); writer.String(file.pcmSha256->c_str());
            }
            writer.EndObject();
        }
        writer.EndArray();
        writer.EndObject();
    }
    writer.EndArray();
    writer.EndObject();

    const auto temporary = uniqueSiblingPath(report, "-track-duplicates.tmp");
    {
        std::ofstream output(temporary, std::ios::binary | std::ios::out);
        output.write(buffer.GetString(), static_cast<std::streamsize>(buffer.GetSize()));
        output.put('\n');
        output.close();
        if (!output) {
            spdlog::error("Cannot write track duplicate report '{}'.", pathToUtf8(temporary));
            fs::remove(temporary, ec);
            return 1;
        }
    }
    if (!MediaConversionTask::InstallOutputFile(temporary, report, false)) {
        spdlog::error("Cannot publish track duplicate report without overwriting '{}'.",
            pathToUtf8(report));
        fs::remove(temporary, ec);
        return 1;
    }
    std::cout << "Track duplicate report written: " << pathToUtf8(report)
        << " (" << groups.size() << " evidence group(s)).\n";
    return 0;
}

void ApplicationServiceOperations::PrintRepairFindings(const AudioRepair::Plan& plan)
{
    PrintRepairFindingCounts(plan);
}

bool ApplicationServiceOperations::ValidateRepairOutput(const fs::path& output,
    const std::vector<MediaDirectoryElement>& libraries)
{
    const auto comparisonPath = [](const fs::path& path) {
        auto key = fs::weakly_canonical(fs::absolute(path));
        if (!key.has_filename() && key.has_relative_path()) key = key.parent_path();
        return key;
    };
    const auto target = comparisonPath(output);
    for (const auto& library : libraries) {
        if (!library.isActive) continue;
        const auto source = comparisonPath(pathFromUtf8(library.mediaPath));
        if (isSameOrChildPath(target, source) || isSameOrChildPath(source, target)) {
            spdlog::error("Repair output overlaps an active source library: '{}'.", pathToUtf8(output));
            return false;
        }
    }
    return true;
}

int BackupCatalogMenu(const fs::path& database, const fs::path& output, std::string_view storageKind,
    const std::vector<fs::path>& sources)
{
    const auto root = absoluteDisplayPath(output / "catalog-backups");
    const auto key = fs::weakly_canonical(root);
    const auto overlapsSource = [&](const fs::path& path) {
        return std::ranges::any_of(sources, [&](const auto& source) {
            const auto sourceKey = fs::weakly_canonical(source);
            return isSameOrChildPath(path, sourceKey) || isSameOrChildPath(sourceKey, path);
        });
    };
    const auto databaseKey = fs::canonical(database);
    if (sources.empty() || overlapsSource(key) || isSameOrChildPath(databaseKey, key)) {
        spdlog::error("Catalog backup destination overlaps a source or the live database.");
        return 1;
    }
    std::string error;
    if (!PlatformUtils::IsLocalCatalogStorage(key, "auto", error)) {
        spdlog::error("Catalog backup destination is not supported: {}", error);
        return 1;
    }
    std::cout << "\nBack up the shared SQLite catalog:\n  Database: " << pathToUtf8(database)
        << "\n  Destination: " << pathToUtf8(root)
        << "\nOnly the database is backed up; audio and exported artifacts are not copied.\n";
    const auto confirmation = ConfirmPreview();
    if (confirmation != MenuConfirmation::Run) return cancelledMenuResult(confirmation);
    PlatformUtils::ScopedCurrentDirectory anchor;
    if (overlapsSource(fs::weakly_canonical(root)) ||
        !anchor.EnterValidatedDirectory(root, fs::weakly_canonical(sources.front()), true) ||
        !anchor.IsAnchored(key)) return 1;
    const auto target = uniqueSiblingPath(key / "catalog", "-backup-", "catalog");
    const auto staged = anchor.ResolvePath(uniqueSiblingPath(target, ".staging-").filename());
    if (!fs::create_directory(staged)) {
        spdlog::error("Could not reserve the catalog backup staging directory.");
        return 1;
    }
    struct RemoveBackupStaging {
        const fs::path& path;
        bool published{false};
        ~RemoveBackupStaging() {
            if (published) return;
            std::error_code ec;
            fs::remove_all(path, ec);
            if (ec) spdlog::warn("Cannot clean catalog backup staging: {}", ec.message());
        }
    } cleanup{staged};
    const auto backupFile = staged / "catalog.sqlite";
    if (!CatalogDatabase::Backup(database, fs::absolute(backupFile), storageKind)) return 1;
    const auto digest = sha256File(backupFile);
    if (!digest) {
        spdlog::error("Could not verify the catalog backup SHA-256.");
        return 1;
    }
    rapidjson::StringBuffer buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    writer.StartObject();
    writer.Key("schemaVersion"); writer.Int(1);
    writer.Key("createdUtc"); writer.String(Jobs::NowUtc().c_str());
    writer.Key("sourceDatabase"); writer.String(pathToUtf8(databaseKey).c_str());
    writer.Key("file"); writer.String("catalog.sqlite");
    writer.Key("sha256"); writer.String(digest->c_str());
    writer.EndObject();
    std::ofstream manifest(staged / "backup-manifest.json", std::ios::binary);
    manifest << buffer.GetString() << '\n';
    manifest.close();
    const auto destination = anchor.ResolvePath(target.filename());
    if (!manifest || !anchor.IsAnchored(root) || overlapsSource(target) ||
        fs::symlink_status(destination).type() != fs::file_type::not_found) {
        spdlog::error("Catalog backup could not be safely published.");
        return 1;
    }
    fs::rename(staged, destination);
    cleanup.published = true;
    if (!anchor.Restore()) {
        spdlog::error("Catalog backup was published at '{}' but the working directory could not be restored.",
            pathToUtf8(target));
        return 1;
    }
    std::cout << "Verified catalog backup: " << pathToUtf8(target) << '\n';
    return ReturnToMenu;
}

std::optional<fs::path> catalogReexportPath(const fs::path& output, std::string directoryId)
{
    if (directoryId.starts_with("adhoc:")) {
        const auto digest = std::string_view(directoryId).substr(6);
        if (digest.size() != 64 || !isLowerHex(digest)) return std::nullopt;
        directoryId[5] = '-';
    } else if (directoryId.empty() ||
        directoryId.find_first_not_of("0123456789abcdefABCDEF-") != std::string::npos) {
        return std::nullopt;
    }
    return absoluteDisplayPath(output / "catalog-json-reexports" / ("library-" + directoryId));
}

int ManageCatalogsMenu()
{
    const auto settings = AppSettingsJson::AppSetting();
    if (!settings) return 1;
    const auto databasePath = absoluteDisplayPath(sharedCatalogDatabasePath(*settings));
    const auto databaseKey = fs::weakly_canonical(databasePath);
    for (const auto& library : settings->MediaDirectoryList) {
        if (library.mediaPath.empty()) continue;
        const auto root = fs::weakly_canonical(pathFromUtf8(library.mediaPath));
        if (isSameOrChildPath(databaseKey, root) || isSameOrChildPath(root, databaseKey)) {
            spdlog::error("Shared catalog database overlaps a configured library.");
            return 1;
        }
    }
    std::vector<CatalogLibraryInfo> entries;
    if (!CatalogDatabase::ListLibraries(databasePath, entries, settings->CatalogStorageKind)) return 1;
    if (entries.empty()) {
        std::cout << "No libraries have been cataloged in SQLite.\n";
        return ReturnToMenu;
    }

    const auto jobs = Jobs::ListRecords();
    const auto exportDirectoryState = [](const fs::path& directory) {
        if (directory.empty()) return std::string("not found");
        std::error_code ec;
        const auto status = fs::symlink_status(directory, ec);
        if (ec == std::errc::no_such_file_or_directory ||
            (!ec && status.type() == fs::file_type::not_found)) return std::string("not found");
        if (ec || !fs::is_directory(status) || PlatformUtils::IsLinkOrReparsePoint(directory)) {
            return std::string("unsafe or unavailable");
        }
        return std::string("present");
    };
    std::cout << "\nShared catalog inventory: " << pathToUtf8(databasePath) << '\n';
    for (std::size_t index = 0; index < entries.size(); ++index) {
        const auto& entry = entries[index];
        std::error_code sourceError;
        const bool sourceReachable = fs::is_directory(entry.currentRoot, sourceError) && !sourceError;
        const auto digest = sha256Text(entry.libraryUid);
        const auto exportKey = digest ? "library-" + *digest : std::string{};
        const auto outputRoot = pathFromUtf8(settings->OutDirectory);
        const auto jsonDirectory = exportKey.empty() ? fs::path{} :
            OutputLayout::Catalog(outputRoot, pathFromUtf8(exportKey));
        const auto jsonExportState = exportDirectoryState(jsonDirectory);
        fs::path archiveDirectory;
        if (!exportKey.empty() && !entry.latestFullRunId.empty() &&
            fs::path(entry.latestFullRunId).filename() == fs::path(entry.latestFullRunId)) {
            archiveDirectory = outputRoot / "catalog-archives" / exportKey / entry.latestFullRunId;
        }
        const auto archiveExportState = exportDirectoryState(archiveDirectory);
        const auto reservationInput = normalizedCatalogPath(databasePath) + '\n' + entry.libraryUid;
        const auto reservation = sha256Text(reservationInput);
        const auto activeJob = reservation ? std::ranges::find_if(jobs, [&](const Jobs::JobRecord& job) {
            return job.catalogReservation == *reservation &&
                (job.status == "running" || job.status == "paused" || job.status == "interrupted" ||
                    job.status == "failed" || job.status == "failed-items" || job.status == "stale");
        }) : jobs.end();
        std::cout << "  " << index + 1 << " - " << entry.name << " [" << entry.lifecycleState << "]"
            << "; albums: " << entry.albumCount << "; tracks: " << entry.fileCount << '\n'
            << "    ID: " << entry.libraryUid << "; profile: " << catalogProfileName(entry.profile)
            << "; last full run: " << entry.latestFullRunStatus << ' ' << entry.latestFullRunUtc
            << " [" << entry.latestFullRunId << "]\n"
            << "    Source: " << pathToUtf8(entry.currentRoot)
            << (sourceReachable ? " [reachable]" : " [unavailable]") << "; "
            << (std::ranges::any_of(settings->MediaDirectoryList, [&](const auto& configured) {
                    return configured.libraryId == entry.libraryUid;
                }) ? "configured" : "not configured") << '\n'
            << "    Current job: " << (activeJob == jobs.end() ? "none" :
                activeJob->id + " [" + activeJob->status + "]") << '\n'
            << "    Exports (presence only; use Validate for integrity): JSON " << jsonExportState
            << "; native archives for latest run " << archiveExportState << '\n';
    }
    for (;;) {
        std::string response;
        const auto choice = ReadManualSetting(
            "Enter a catalog number, BACKUP for a verified SQLite backup, or Enter/BACK to return: ", response);
        if (choice != MenuConfirmation::Run) return cancelledMenuResult(choice);
        if (response.empty() || response == "BACK") return ReturnToMenu;
        if (response == "BACKUP") {
            std::vector<fs::path> sources;
            for (const auto& library : settings->MediaDirectoryList) {
                if (!library.mediaPath.empty()) sources.push_back(pathFromUtf8(library.mediaPath));
            }
            for (const auto& library : entries) sources.push_back(library.currentRoot);
            return BackupCatalogMenu(databasePath, pathFromUtf8(settings->OutDirectory),
                settings->CatalogStorageKind, sources);
        }
        std::size_t selected = 0;
        const auto parsed = std::from_chars(response.data(), response.data() + response.size(), selected);
        if (parsed.ec != std::errc{} || parsed.ptr != response.data() + response.size() ||
            selected == 0 || selected > entries.size()) {
            std::cout << "Invalid selection. Choose a listed catalog number.\n";
            continue;
        }

        const auto& library = entries[selected - 1];
        if (library.lifecycleState != "active") {
            std::cout << "This catalog is already inactive.\n";
            continue;
        }
        if (isSameOrChildPath(databaseKey, fs::weakly_canonical(library.currentRoot))) {
            spdlog::error("Shared catalog database overlaps the recorded source.");
            return 1;
        }
        std::string action;
        const auto actionChoice = ReadManualSetting(
            "Choose 1 to validate, 2 to forget, 3 to export JSON, 4 to relink, or Enter to return: ", action);
        if (actionChoice != MenuConfirmation::Run) return cancelledMenuResult(actionChoice);
        if (action.empty()) return ReturnToMenu;
        const auto libraryDigest = sha256Text(library.libraryUid);
        const auto exportKey = libraryDigest ? "library-" + *libraryDigest : std::string{};
        const auto outputRoot = pathFromUtf8(settings->OutDirectory);
        const auto jsonDirectory = exportKey.empty() ? fs::path{} :
            OutputLayout::Catalog(outputRoot, pathFromUtf8(exportKey));
        fs::path archiveDirectory;
        if (!exportKey.empty() && !library.latestFullRunId.empty() &&
            fs::path(library.latestFullRunId).filename() == fs::path(library.latestFullRunId)) {
            archiveDirectory = outputRoot / "catalog-archives" / exportKey / library.latestFullRunId;
        }
        const auto jsonExportState = exportDirectoryState(jsonDirectory);
        const auto archiveExportState = exportDirectoryState(archiveDirectory);
        if (action == "1") {
            DirectoryContentEntryList albums;
            if (!CatalogDatabase::Validate(databasePath, settings->CatalogStorageKind) ||
                !CatalogDatabase::ReadAlbums(databasePath, { library.libraryUid }, albums,
                    settings->CatalogStorageKind, std::span(&library, 1))) return 1;
            std::size_t tracks = 0;
            for (const auto& album : albums) tracks += album.trackList.size();
            if (albums.size() != library.albumCount || tracks != library.fileCount) {
                spdlog::error("Catalog counts changed or do not match the committed records. Refresh and retry.");
                return 1;
            }
            std::cout << "Validated " << albums.size() << " committed albums and " << tracks
                << " track records. Source audio was not checked.\n";
            if (jsonExportState == "unsafe or unavailable") {
                spdlog::error("Catalog JSON export directory is unsafe or unavailable.");
                return 1;
            }
            if (jsonExportState == "present" &&
                !validateCatalogExport(jsonDirectory, databasePath, library, settings->CatalogStorageKind, false)) return 1;
            const auto reexport = catalogReexportPath(outputRoot, library.libraryUid);
            if (!reexport || exportDirectoryState(*reexport) == "unsafe or unavailable") {
                spdlog::error("Catalog JSON re-export location is unsafe or unavailable.");
                return 1;
            }
            if (exportDirectoryState(*reexport) == "present" &&
                !validateCatalogExport(*reexport, databasePath, library, settings->CatalogStorageKind, true)) return 1;
            if (archiveExportState == "unsafe or unavailable") {
                spdlog::error("Catalog native archive directory is unsafe or unavailable.");
                return 1;
            }
            if (archiveExportState == "present") {
                ScanManifestData archived;
                if (!parseScanManifest(archiveDirectory / "scan-manifest.json", archived) ||
                    archived.id != library.latestFullRunId) {
                    spdlog::error("Native archive manifest does not match the committed run.");
                    return 1;
                }
                if (!validateScanManifest(archiveDirectory, {}, nullptr, nullptr, true)) return 1;
                std::cout << "Validated native archive manifest and archive hashes.\n";
            }
            return ReturnToMenu;
        }
        if (action == "3") {
            const auto reexport = catalogReexportPath(outputRoot, library.libraryUid);
            if (!reexport) {
                spdlog::error("The catalog ID is not a safe export directory name.");
                return 1;
            }
            const auto& target = *reexport;
            const auto targetKey = fs::weakly_canonical(target);
            if (isSameOrChildPath(databaseKey, targetKey) || isSameOrChildPath(targetKey, databaseKey)) {
                spdlog::error("Catalog JSON destination overlaps the live database.");
                return 1;
            }
            const auto tempKey = fs::weakly_canonical(fs::temp_directory_path());
            for (const auto& entry : entries) {
                const auto root = fs::weakly_canonical(entry.currentRoot);
                if (isSameOrChildPath(targetKey, root) || isSameOrChildPath(root, targetKey) ||
                    isSameOrChildPath(tempKey, root)) {
                    spdlog::error("Catalog JSON destination or staging overlaps a cataloged source.");
                    return 1;
                }
            }
            for (const auto& configured : settings->MediaDirectoryList) {
                if (configured.mediaPath.empty()) continue;
                const auto root = fs::weakly_canonical(pathFromUtf8(configured.mediaPath));
                if (isSameOrChildPath(targetKey, root) || isSameOrChildPath(root, targetKey) ||
                    isSameOrChildPath(tempKey, root)) {
                    spdlog::error("Catalog JSON destination or staging overlaps a configured source.");
                    return 1;
                }
            }
            std::cout << "Export committed records without reading audio:\n  " << pathToUtf8(target)
                << "\nThis replaces manifest-owned exports only. Native archives are not included.\n";
            const auto confirm = ConfirmPreview();
            if (confirm != MenuConfirmation::Run) return cancelledMenuResult(confirm);
            auto albums = std::make_shared<DirectoryContentEntryList>();
            if (!CatalogDatabase::ReadAlbums(databasePath, { library.libraryUid }, *albums,
                    settings->CatalogStorageKind, std::span(&library, 1))) return 1;
            if (albums->empty()) {
                spdlog::error("There are no committed album records to export.");
                return 1;
            }
            const auto staging = makeScanStagingDirectory(library.currentRoot);
            struct RemoveStaging {
                const fs::path& path;
                ~RemoveStaging() {
                    std::error_code ec;
                    fs::remove_all(path, ec);
                    if (ec) spdlog::warn("Cannot remove catalog export staging: {}", ec.message());
                }
            } cleanup{staging};
            ScanManifestData manifest;
            manifest.id = pathToUtf8(staging.filename());
            manifest.producingCatalogRunId = library.latestFullRunId;
            for (auto& album : *albums) album.scanManifestId = manifest.id;
            std::size_t nextBatch = 0;
            const auto openBatch = [&] {
                return std::ofstream(staging / ("media_out_export_" + std::to_string(++nextBatch) + ".json"),
                    std::ios::binary);
            };
            const auto write = [&](const fs::path&, const std::optional<fs::path>&, const std::string& json,
                std::size_t, bool) {
                const auto limit = settings->JsonBatchTargetBytes;
                if (limit < 2 || json.size() > limit - 2) {
                    spdlog::error("A catalog record exceeds the configured JSON batch byte limit.");
                    return false;
                }
                auto output = openBatch();
                output << '[' << json << ']';
                output.close();
                return static_cast<bool>(output);
            };
            const auto stream = [&](const fs::path&, const AlbumCollection::AlbumJsonStreamWriter& serialize,
                std::size_t) {
                auto output = openBatch();
                output.put('[');
                if (!output || !serialize(output)) return false;
                output.put(']');
                output.close();
                return static_cast<bool>(output);
            };
            AlbumCollection collection;
            if (!collection.SaveAlbumsToJSON(albums, library.currentRoot, write,
                    settings->JsonBatchTargetBytes, manifest.id, nullptr, stream) ||
                !writeScanManifest(staging, manifest, MetadataSidecarFormat::None)) {
                spdlog::error("Could not stage a complete catalog export.");
                return 1;
            }
            PlatformUtils::ScopedCurrentDirectory anchor;
            if (!anchor.EnterValidatedDirectory(targetKey, library.currentRoot, true) ||
                !anchor.IsAnchored(targetKey) ||
                !installGeneratedFiles(staging, anchor.ResolvePath("."), true) ||
                !anchor.IsAnchored(target) || !anchor.Restore()) {
                spdlog::error("Could not publish the catalog export safely.");
                return 1;
            }
            std::cout << "Catalog JSON exported to " << pathToUtf8(target) << '\n';
            return ReturnToMenu;
        }
        if (action == "4") {
            const auto configured = std::ranges::find(settings->MediaDirectoryList, library.libraryUid,
                &MediaDirectoryElement::libraryId);
            if (configured == settings->MediaDirectoryList.end() || configured->mediaPath.empty()) {
                spdlog::error("Set a configured root for this library ID before relinking.");
                return 1;
            }
            const auto newRoot = absoluteDisplayPath(pathFromUtf8(configured->mediaPath));
            const auto newKey = fs::canonical(newRoot);
            if (isSameOrChildPath(newKey, library.currentRoot) && isSameOrChildPath(library.currentRoot, newKey)) {
                std::cout << "The configured root already matches the committed root.\n";
                return ReturnToMenu;
            }
            for (const auto& other : settings->MediaDirectoryList) {
                if (other.libraryId == library.libraryUid || other.mediaPath.empty()) continue;
                const auto otherKey = fs::weakly_canonical(pathFromUtf8(other.mediaPath));
                if (isSameOrChildPath(newKey, otherKey) || isSameOrChildPath(otherKey, newKey)) {
                    spdlog::error("Relink destination overlaps configured library '{}'.", other.mediaPath);
                    return 1;
                }
            }
            std::cout << "Relink " << library.name << " (" << library.libraryUid << ")\n  From: "
                << pathToUtf8(library.currentRoot) << "\n  To: " << pathToUtf8(newRoot)
                << "\nAll current file paths and snapshots must match; source files will not change.\n";
            std::string confirmation;
            const auto confirm = ReadManualSetting("Type RELINK to verify and update the catalog: ", confirmation);
            if (confirm != MenuConfirmation::Run) return cancelledMenuResult(confirm);
            if (confirmation != "RELINK") {
                std::cout << "Relink canceled; no catalog records changed.\n";
                return ReturnToMenu;
            }
            if (!CatalogDatabase::RelinkLibrary(databasePath, library, newRoot, settings->CatalogStorageKind)) return 1;
            std::cout << "Catalog root relinked. Library ID and history retained.\n";
            return ReturnToMenu;
        }
        if (action != "2") {
            std::cout << "Invalid action. Enter 1, 2, 3 or 4.\n";
            continue;
        }
        std::cout << "Forgetting '" << library.name
            << "' excludes it from matching but preserves records, exports and source files.\n";
        std::string confirmation;
        const auto confirm = ReadManualSetting("Type FORGET to deactivate this catalog: ", confirmation);
        if (confirm != MenuConfirmation::Run) return cancelledMenuResult(confirm);
        if (confirmation != "FORGET") {
            std::cout << "Forget cancelled.\n";
            return ReturnToMenu;
        }
        if (!CatalogDatabase::ForgetLibrary(databasePath, library, settings->CatalogStorageKind)) return 1;
        std::cout << "Catalog forgotten. A new successful catalog run will reactivate it.\n";
        return ReturnToMenu;
    }
}

namespace
{
struct MenuEntry {
    char number;
    ConvertActionEnum action;
    const char* label;
    const char* details;
};

constexpr std::array<MenuEntry, 5> MenuEntries{ {
    { '1', ConvertActionEnum::ConvertLibraryEnum,
        "Convert library",
        "      Input: all regular files and directories in the active source libraries, recursively.\n"
        "      Output: OutDirectory/normalized-flac/<mediaName>, retaining relative folder structure.\n"
        "              16-bit / 44.1 kHz FLAC with dithering, mapped tags/pictures, original FLAC\n"
        "              metadata sidecars per MetadataSidecars (binary/JSON; disabled/optional/required);\n"
        "              other files in written folders are copied unchanged.\n"
        "              Folders with audio but nothing to convert are skipped and listed in the audit.\n"
        "      Changes: source files are untouched; existing output files are rejected.\n"
        "               Resampling/depth reduction loses information in the output audio.\n"
        "      Audit: conversion-audit.json lists preservation differences and installation states.\n"
        "             Newly created failed library folders receive an error prefix; existing folders stay.\n"
        "      Rejects sources below 16-bit / 44.1 kHz or whose depth/rate cannot be verified.\n"
        "      RUN confirms execution; the first error stops processing without whole-batch rollback.\n" },
    { '2', ConvertActionEnum::CatalogLibraryEnum, "Catalog library",
        "      Input: active configured audio libraries; reads tags and technical metadata.\n"
        "      Output: a shared SQLite catalog and JSON interchange batches under OutDirectory.\n"
        "              Optional byte-exact FLAC metadata archives can be created.\n"
        "      Changes: complete library records publish transactionally; source audio is read-only.\n" },
    { '3', ConvertActionEnum::ProcessJSONEnum, "Find duplicate albums",
        "      Input: choose committed libraries from the shared SQLite catalog; matching\n"
        "             uses the saved catalog snapshot, not JSON exports or an audio rescan.\n"
        "             Incomplete or unavailable catalogs are shown but cannot be selected.\n"
        "      Output: duplicate reports in the console; matching album folders can be opened.\n"
        "      Changes: pauses during review; an explicitly confirmed choice copies a whole\n"
        "               album to OutDirectory/quarantine; sources are never changed.\n" },
    { '4', ConvertActionEnum::RepairEnum, "Inspect & repair files",
        "      Input: FLAC/MP3 files in active source libraries, recursively.\n"
        "      Output: findings and, after explicit confirmation, repaired copies under OutDirectory.\n"
        "      Sources are never modified; unsupported or ambiguous findings remain for review.\n" },
    { '5', ConvertActionEnum::MoreToolsEnum, "More tools",
        "      Unfinished work: resume paused or interrupted conversion and repair runs.\n"
        "      Manage catalogs: view the shared inventory and forget catalogs without deleting records.\n" }
} };

void ShowActionDetails(const MenuEntry& entry, const RepairIntegrity::Categories& categories)
{
    std::cout << "\n" << entry.number << " - " << entry.label << '\n';
    switch (entry.action) {
    case ConvertActionEnum::ConvertLibraryEnum:
        std::cout << "      Choose FLAC, MP3, Opus or AAC, then review the configured target profile.\n"
            "      Output is written to the target-specific folder under OutDirectory; sources are unchanged.\n"
            "      Existing output is not overwritten unless enabled for this run.\n";
        break;
    case ConvertActionEnum::CatalogLibraryEnum:
        std::cout << "      Reads metadata from selected configured libraries and updates their catalogs.\n"
            "      SQLite is the primary store; JSON batches can be exported for interchange.\n"
            "      Optional byte-exact FLAC metadata archives can be enabled for this run.\n"
            "      Source audio is read-only.\n";
        break;
    case ConvertActionEnum::RepairEnum:
        std::cout << "      Inspects FLAC/MP3 metadata and stream findings, then creates repaired copies\n"
            "      only for safe, supported fixes. Output is under OutDirectory/repaired-metadata.\n"
            "      Source files are never modified.\n";
        std::cout << "  " << RepairCategoryOptions::Summary(categories) << '\n';
        break;
    case ConvertActionEnum::MoreToolsEnum:
        std::cout << "      Open maintenance tools for unfinished work and catalog management.\n";
        break;
    default:
        std::cout << entry.details;
        break;
    }
}

ConvertActionEnum GetMoreToolsAction()
{
    for (;;) {
        std::cout << "\nMore tools\n"
            "  1 - Unfinished work\n"
            "  2 - Manage catalogs\n"
            "  0 - Back to main menu\n"
            "Choose a tool: " << std::flush;
        std::string input;
        if (!std::getline(std::cin, input)) {
            if (std::cin.eof()) return ConvertActionEnum::ExitEnum;
            spdlog::error("Cannot read More tools selection from standard input.");
            return ConvertActionEnum::NullEnum;
        }
        input = trimMenuResponse(input);
        if (input == "0") return ConvertActionEnum::BackToMainMenuEnum;
        if (input == "1") {
            std::cout << "Lists paused or interrupted conversion, catalog and repair jobs.\n";
            return ConvertActionEnum::UnfinishedWorkEnum;
        }
        if (input == "2") {
            std::cout << "Check, export, relink or forget saved library catalogs.\n";
            return ConvertActionEnum::ManageCatalogsEnum;
        }
        std::cout << "Invalid selection. Choose 1, 2 or 0.\n";
    }
}
}

ConvertActionEnum GetUserAction(const RepairIntegrity::Categories& categories)
{
    std::cout << "\nSelect run option\n"
        "Uses active configured libraries. Details and a preview follow selection.\n\n";
    const auto visibleEnd = MenuEntries.begin() + 5;
    for (auto entry = MenuEntries.begin(); entry != visibleEnd; ++entry) {
        std::cout << "  " << entry->number << " - " << entry->label << '\n';
    }
    std::cout << "  0 - Exit without running an action\n"
        "  ? - Help: input, output and changes for all options\n\n";
    for (;;) {
        std::cout << "Enter one of the listed numbers, 0 to exit, or ? for help: " << std::flush;
        std::string input;
        if (!std::getline(std::cin, input)) {
            if (std::cin.eof()) {
                return ConvertActionEnum::ExitEnum;
            }
            spdlog::error("Cannot read menu selection from standard input.");
            return ConvertActionEnum::NullEnum;
        }
        input = trimMenuResponse(input);
        if (input.size() != 1) {
            std::cout << "Invalid selection. Enter one option number.\n";
            continue;
        }
        if (input == "0") {
            return ConvertActionEnum::ExitEnum;
        }
        if (input == "?") {
            std::cout << "\nAll actions use active MediaDirectoryList libraries; OutDirectory is the output root.\n";
            for (auto visible = MenuEntries.begin(); visible != visibleEnd; ++visible) {
                ShowActionDetails(*visible, categories);
            }
            continue;
        }
        const auto entry = std::find_if(MenuEntries.begin(), visibleEnd,
            [&](const MenuEntry& option) { return option.number == input[0]; });
        if (entry == visibleEnd) {
            std::cout << "Invalid selection. Choose a listed option or 0 to exit.\n";
            continue;
        }
        if (entry->action == ConvertActionEnum::MoreToolsEnum) {
            const auto action = GetMoreToolsAction();
            if (action == ConvertActionEnum::BackToMainMenuEnum) continue;
            return action;
        }
        ShowActionDetails(*entry, categories);
        return entry->action;
    }
}

int RunLegacyMenu()
{
    spdlog::debug("FFmpeg version: {}.{}.{}", LIBAVCODEC_VERSION_MAJOR, LIBAVCODEC_VERSION_MINOR, LIBAVCODEC_VERSION_MICRO);



#ifdef _WIN32
    SetConsoleCP(CP_UTF8);         // For input
    SetConsoleOutputCP(CP_UTF8); // For Unicode output
//    std::wcout.imbue(std::locale("en_US.utf8"));
    //SetConsoleCP(CP_UTF8);
    //// Enable ANSI escape codes in Windows Console
    //HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    //DWORD dwMode = 0;
    //GetConsoleMode(hOut, &dwMode);
    //dwMode |= ENABLE_VIRTUAL_TERMINAL_PROCESSING;
    //SetConsoleMode(hOut, dwMode);
#endif

    auto appSettingPtr = AppSettingsJson::AppSetting();
    if (appSettingPtr == nullptr)
    {
        spdlog::error("Failed to load Configuration File");

        return 1;
    }

    RunLogging::SetFileLevel(static_cast<spdlog::level::level_enum>(appSettingPtr->LogLevel));
    FFmpeg::initialize_ffmpeg_logging();


	std::vector<MediaDirectoryElement> mediaList;

    //std::cout << "App Settings: " << std::filesystem::path(AppSettingsJson::DefaultConfigDirectory) / AppSettingsJson::DefaultConfigFileName << std::endl;
    spdlog::info("Output root (OutDirectory): {}", appSettingPtr->OutDirectory);
    spdlog::debug("Shared catalog database: {}",
        pathToUtf8(sharedCatalogDatabasePath(*appSettingPtr)));
    spdlog::debug("Configured detailed log level: {}", appSettingPtr->LogLevel);
    spdlog::debug("Use Async Metadata Reads: {}", appSettingPtr->UseAsyncMetadataReads);
    spdlog::debug("Metadata Scan Max Threads: {}", appSettingPtr->MetadataScanMaxThreads);
    spdlog::debug("Albums Split Threshold: {}", appSettingPtr->AlbumsSplitThreshold);

	for (auto& mediaEntry : appSettingPtr->MediaDirectoryList)
	{
		auto activeFlag = mediaEntry.isActive ? "Active" : "Inactive";
        spdlog::debug("{} - Media Path: {} [{}]", activeFlag, mediaEntry.mediaPath, mediaEntry.mediaName.value_or(""));

        if (mediaEntry.isActive)
        {
            mediaList.push_back(mediaEntry);
        }
	}

    spdlog::info("Loaded {} active media libraries.", mediaList.size());
    ShowUnfinishedWorkBanner();


    const auto executeAction = [&](ConvertActionEnum action, ManualOperationSummary& summary) {
        if (action != ConvertActionEnum::ExitEnum) {
            spdlog::info("Starting menu option {}.", static_cast<int>(action));
            for (std::size_t index = 0; index < mediaList.size(); ++index) {
                spdlog::info("Source library [{}/{}]: '{}' ({}).", index + 1, mediaList.size(),
                    mediaList[index].mediaPath, mediaList[index].mediaName.value_or(""));
            }
        }
        switch (action)
        {
        case ConvertActionEnum::ConvertLibraryEnum:
            return ConvertLibraryMenu(mediaList, pathFromUtf8(appSettingPtr->OutDirectory), summary);

        case ConvertActionEnum::CatalogLibraryEnum:
            return CatalogConfiguredLibraries(mediaList, pathFromUtf8(appSettingPtr->OutDirectory), summary);

        case ConvertActionEnum::ProcessJSONEnum: //3
        {
            summary.unit = "duplicate pairs processed";
            summary.outputDescription = "console reports and matching album folders (see reports above).";
            DuplicateReview::Options review{ pathFromUtf8(appSettingPtr->OutDirectory), {} };
            std::vector<CatalogLibraryInfo> databaseLibraries;
            const auto databasePath = sharedCatalogDatabasePath(*appSettingPtr);
            if (!CatalogDatabase::ListLibraries(databasePath, databaseLibraries,
                    appSettingPtr->CatalogStorageKind)) {
                return 1;
            }
            std::vector<CatalogInventoryEntry> entries;
            for (const auto& databaseLibrary : databaseLibraries) {
                CatalogInventoryEntry entry;
                entry.libraryUid = databaseLibrary.libraryUid;
                entry.name = databaseLibrary.name;
                entry.sourcePath = databaseLibrary.currentRoot;
                entry.albumCount = static_cast<std::size_t>(databaseLibrary.albumCount);
                entry.trackCount = static_cast<std::size_t>(databaseLibrary.fileCount);
                const auto configured = std::ranges::find(appSettingPtr->MediaDirectoryList,
                    databaseLibrary.libraryUid, &MediaDirectoryElement::libraryId);
                if (configured == appSettingPtr->MediaDirectoryList.end()) {
                    entry.status = "orphan";
                    entry.reason = "No configured library uses this stable ID.";
                }
                else {
                    entry.active = configured->isActive;
                    entry.name = configured->outputName();
                    entry.sourcePath = absoluteDisplayPath(pathFromUtf8(configured->mediaPath));
                    if (normalizedCatalogPath(entry.sourcePath) != normalizedCatalogPath(databaseLibrary.currentRoot)) {
                        entry.status = "root-changed";
                        entry.reason = "The configured source root changed; catalog this library before matching.";
                    }
                    else if (databaseLibrary.lifecycleState != "active" ||
                        databaseLibrary.latestFullRunStatus != "committed") {
                        entry.status = "incomplete";
                        entry.reason = "The shared catalog has no committed full-library run.";
                    }
                    else {
                        entry.status = "ready";
                        entry.reason = "Last committed full run: " + databaseLibrary.latestFullRunUtc +
                            "; profile: " + databaseLibrary.profile + ".";
                    }
                }
                entries.push_back(std::move(entry));
            }
            std::vector<CatalogInventoryEntry> selected;
            const auto selection = SelectDuplicateCatalogs(entries, selected);
            if (selection != MenuConfirmation::Run) {
                return cancelledMenuResult(selection);
            }
            std::vector<std::string> libraryUids;
            std::vector<CatalogLibraryInfo> selectedSnapshots;
            for (const auto& entry : selected) {
                review.libraryRoots.push_back(absoluteDisplayPath(entry.sourcePath));
                libraryUids.push_back(entry.libraryUid);
                const auto snapshot = std::ranges::find(databaseLibraries, entry.libraryUid,
                    &CatalogLibraryInfo::libraryUid);
                if (snapshot == databaseLibraries.end()) {
                    spdlog::error("No inventory snapshot for selected library '{}'.", entry.libraryUid);
                    return 1;
                }
                selectedSnapshots.push_back(*snapshot);
            }
            for (std::size_t i = 0; i < selectedSnapshots.size(); ++i) {
                for (std::size_t j = i + 1; j < selectedSnapshots.size(); ++j) {
                    std::error_code leftError, rightError;
                    const auto left = fs::weakly_canonical(selectedSnapshots[i].currentRoot, leftError);
                    const auto right = fs::weakly_canonical(selectedSnapshots[j].currentRoot, rightError);
                    if (leftError || rightError ||
                        isSameOrChildPath(left, right) || isSameOrChildPath(right, left)) {
                        spdlog::error("Selected catalog roots overlap or cannot be resolved: '{}' and '{}'. "
                            "Select non-overlapping collections.",
                            selectedSnapshots[i].libraryUid, selectedSnapshots[j].libraryUid);
                        return 1;
                    }
                }
            }
            DirectoryContentEntryList catalogAlbums;
            if (!CatalogDatabase::ReadAlbums(databasePath, libraryUids, catalogAlbums,
                    appSettingPtr->CatalogStorageKind, selectedSnapshots)) {
                return 1;
            }
            std::cout << "\nOperation preview: find duplicate albums\n  Selected collections: ";
            for (std::size_t i = 0; i < selected.size(); ++i) {
                std::cout << (i == 0 ? "" : ", ") << selected[i].name;
            }
            std::cout << "\n  Source: shared SQLite catalog (" << pathToUtf8(databasePath) << ')'
                << "\n  Current albums: " << catalogAlbums.size() << '\n';
            for (const auto& entry : selected) {
                std::cout << "    Library: " << entry.name << " — "
                    << pathToUtf8(entry.sourcePath) << '\n';
            }
            const auto policy = effectiveDuplicateOptions();
            const auto enabled = [](bool value) { return value ? "on" : "off"; };
            std::cout << "  Matching policy: duration tolerance " << policy.durationTolerancePercent
                << "% or " << policy.durationToleranceSeconds << " s (whichever is greater); minimum tracks "
                << policy.minMatchingTracks << "; fuzzy names " << enabled(policy.fuzzyNames)
                << "; edition stripping " << enabled(policy.stripEditionText) << "; partial matches "
                << enabled(policy.partialMatches) << " (minimum coverage " << policy.partialMinCoverage * 100 << "%).\n";
            std::cout << "  Output: console reports and matching album folders only on request.\n"
                "  Matches are grouped; Enter continues, STOP ends review, and OPEN opens the group folders.\n"
                "  Optional: choose an album number, then type COPY to copy its entire folder to:\n"
                "    " << pathToUtf8(OutputLayout::Quarantine(review.outputRoot)) << "\n"
                "  The last remaining album of a group cannot be quarantined.\n"
                "  Copies are verified; source albums are never modified or deleted, and no destination is\n"
                "  overwritten. Delete reviewed originals yourself if wanted, then run option 2.\n"
                "  Duplicate matching reads the committed catalog snapshot; track metadata is not rescanned.\n";
            const auto confirmation = ConfirmPreview();
            if (confirmation != MenuConfirmation::Run) {
                return cancelledMenuResult(confirmation);
            }
            summary.Start();
            return ProcessCatalogDuplicateAlbums(catalogAlbums, true, &summary, &review, {}, nullptr,
                selectedSnapshots, databasePath);
        }

        case ConvertActionEnum::ExitEnum: //0 or end of input
            return 0;

        case ConvertActionEnum::RepairEnum: //7
            return RepairConfiguredLibraries(appSettingPtr->MediaDirectoryList, pathFromUtf8(appSettingPtr->OutDirectory),
                appSettingPtr->RepairCategories, summary);

        case ConvertActionEnum::UnfinishedWorkEnum: //8
            return ManageUnfinishedWork();

        case ConvertActionEnum::ManageCatalogsEnum:
            return ManageCatalogsMenu();

        case ConvertActionEnum::BackToMainMenuEnum:
            return ReturnToMenu;

        default:
            spdlog::error("Action not found: {}", static_cast<int>(action));
            return 2;
        }
    };
    for (;;) {
        const auto action = GetUserAction(appSettingPtr->RepairCategories);
        ManualOperationSummary summary;
        int result = 1;
        try {
            result = executeAction(action, summary);
        }
        catch (const fs::filesystem_error& error) {
            spdlog::error("Filesystem error: {}", error.what());
        }
        catch (const std::exception& error) {
            spdlog::error("Menu action failed: {}", error.what());
        }
        if (result != ReturnToMenu && (summary.started || result != 0)) {
            summary.Print(result);
        }
        if (result != ReturnToMenu) {
            return result;
        }
    }
}

int RunWithArgumentsImpl(const std::vector<const char*>& arguments)
{
    if (arguments.size() == 1) {
        try {
            return RunLegacyMenu();
        }
        catch (const fs::filesystem_error& error) {
            spdlog::error("Filesystem error: {}", error.what());
            return 1;
        }
        catch (const std::exception& error) {
            spdlog::error("Menu action failed: {}", error.what());
            return 1;
        }
    }

    CommandLineOptions options;
    const int parseResult = ParseCommandLine(
        static_cast<int>(arguments.size()), arguments.data(), options);
    if (parseResult != 1) {
        return parseResult;
    }
    return ApplicationServices::Run(options);
}

namespace
{
const char* workerOperationName(CommandAction action)
{
    switch (action) {
    case CommandAction::Convert: return "convert";
    case CommandAction::Repair: return "repair";
    case CommandAction::Catalog: return "catalog";
    case CommandAction::Duplicates: return "duplicates";
    case CommandAction::TrackDuplicates: return "trackDuplicates";
    case CommandAction::ListCatalogs: return "listCatalogs";
    case CommandAction::ListSourceFolders: return "listSourceFolders";
    case CommandAction::ForgetCatalog: return "forgetCatalog";
    case CommandAction::DeleteCatalog: return "deleteCatalog";
    case CommandAction::Database: return "database";
    case CommandAction::ExportCatalogCsv: return "exportCatalogCsv";
    case CommandAction::InitializeDefaultConfig: return "initialize default config";
    case CommandAction::ReadConfiguration: return "read configuration";
    case CommandAction::CheckConfigurationUpgrade: return "check configuration upgrade";
    case CommandAction::MigrateConfiguration: return "migrate configuration";
    case CommandAction::ValidateConfiguration: return "validate configuration";
    case CommandAction::SaveConfiguration: return "save configuration";
    case CommandAction::Resume: return "resume";
    case CommandAction::Jobs: return "jobs";
    default: return "unknown";
    }
}

int runWorkerOperation(const CommandLineOptions& options, std::string& output)
{
    std::vector<std::string> logArguments{ "AudioLibraryToolkit", workerOperationName(options.action) };
    if (options.configPathSpecified) {
        logArguments.emplace_back("--config");
        logArguments.push_back(options.configPath);
    }
    std::vector<const char*> logArgumentPointers;
    logArgumentPointers.reserve(logArguments.size());
    for (const auto& argument : logArguments) {
        logArgumentPointers.push_back(argument.c_str());
    }

    RunLogging::Start(std::string("worker ") + workerOperationName(options.action));
    logConfigurationPath(logArgumentPointers);
    std::ostringstream captured;
    auto* previous = std::cout.rdbuf(captured.rdbuf());
    int result = 1;
    try {
        result = ApplicationServices::Run(options);
    }
    catch (const std::exception& error) {
        std::cout.rdbuf(previous);
        spdlog::error("Worker command failed: {}", error.what());
        RunLogging::Finish(result);
        throw;
    }
    std::cout.rdbuf(previous);
    output = captured.str();
    RunLogging::Finish(result);
    return result;
}
}

int RunWithArguments(const std::vector<const char*>& arguments)
{
#ifdef _WIN32
    if (GetConsoleCP() != CP_UTF8) SetConsoleCP(CP_UTF8);
    if (GetConsoleOutputCP() != CP_UTF8) SetConsoleOutputCP(CP_UTF8);
#endif
    if (arguments.size() == 2 && arguments[1] != nullptr &&
        std::string_view(arguments[1]) == "--worker") {
        std::string processGroupError;
        if (!prepareWorkerProcessGroup(processGroupError)) {
            std::cerr << processGroupError << '\n';
            return 1;
        }
        RunLogging::SetConsoleToStderr(true);
        spdlog::set_default_logger(spdlog::stderr_color_mt("worker-startup"));
        if (!FFmpegRuntime::ValidateLibraries()) return 1;
        std::ostream protocolOutput(std::cout.rdbuf());
        return WorkerProtocol::Run(std::cin, protocolOutput, runWorkerOperation);
    }

    const std::string operation = arguments.size() == 1
        ? "interactive menu" : (arguments[1] == nullptr ? "command line" : arguments[1]);
    // A configured category override requires JSON-only stdout, while legacy runs keep all console progress.
    bool deferRepairConsole = false;
    if (operation == "catalog-export") {
        for (auto it = arguments.begin() + 2; it != arguments.end(); ++it) {
            const std::string_view arg(*it);
            if (arg == "--") break;
            if (arg == "--preview" || arg.starts_with("--preview=")) {
                RunLogging::SetConsoleToStderr(true);
                break;
            }
        }
    }
    if (operation == "repair") {
        for (auto it = arguments.begin() + 2; it != arguments.end(); ++it) {
            const std::string_view arg(*it);
            if (arg == "--") break;
            if (arg == "--dry-run" || arg.starts_with("--dry-run=")) {
                RunLogging::SetConsoleToStderr(true);
                deferRepairConsole = true;
                break;
            }
        }
    }
    RunLogging::Start(operation, std::nullopt, deferRepairConsole);
    logConfigurationPath(arguments);
    if (!FFmpegRuntime::ValidateLibraries()) {
        RunLogging::Finish(1);
        return 1;
    }
    int result = 1;
    try {
        result = RunWithArgumentsImpl(arguments);
    }
    catch (const std::exception& error) {
        spdlog::error("Application request failed: {}", error.what());
    }
    RunLogging::Finish(result);
    return result;
}

#ifdef _WIN32
int wmain(int argc, wchar_t* argv[])
{
    std::vector<std::string> utf8Arguments;
    utf8Arguments.reserve(static_cast<std::size_t>(argc));
    for (int index = 0; index < argc; ++index) {
        const auto argument = fs::path(argv[index]).u8string();
        utf8Arguments.emplace_back(reinterpret_cast<const char*>(argument.data()), argument.size());
    }

    std::vector<const char*> argumentPointers;
    argumentPointers.reserve(utf8Arguments.size());
    for (const auto& argument : utf8Arguments) {
        argumentPointers.push_back(argument.c_str());
    }
    return RunWithArguments(argumentPointers);
}
#else
int main(int argc, char* argv[])
{
    std::vector<const char*> arguments;
    arguments.reserve(static_cast<std::size_t>(argc));
    for (int index = 0; index < argc; ++index) {
        arguments.push_back(argv[index]);
    }
    return RunWithArguments(arguments);
}
#endif
