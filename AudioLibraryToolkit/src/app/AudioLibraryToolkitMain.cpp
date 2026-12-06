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
#include <exception>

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
    NullEnum, ConverEnum, CreateJSONEnum, ProcessJSONEnum, PopulateJsonToDBEnum,
    ConvertMp3Enum = 6, RepairEnum, UnfinishedWorkEnum, ExitEnum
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

fs::path uniqueSiblingPath(const fs::path& path, const char* marker)
{
    static std::atomic_uint64_t sequence{ 0 };
    const auto timestamp = std::chrono::steady_clock::now().time_since_epoch().count();
#ifdef _WIN32
    const auto processId = _getpid();
#else
    const auto processId = getpid();
#endif
    fs::path filename = ".afc";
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
    std::vector<ScanManifestBatch> batches;
    std::vector<ScanManifestArchive> archives;
    std::map<std::string, std::size_t> unsupportedFormats;
};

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

bool isLowerHex(const std::string& value)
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
    return name.size() == prefix.size() + 64 + suffix.size() &&
        name.starts_with(prefix) && name.ends_with(suffix) &&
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
        document["batches"].Empty() ||
        !document.HasMember("archives") || !document["archives"].IsArray()) {
        spdlog::error("Invalid scan manifest '{}'.", pathToUtf8(path));
        return false;
    }

    ScanManifestData parsed;
    parsed.id = std::string(document["scanId"].GetString(),
        document["scanId"].GetStringLength());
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
    bool archiveFlacMetadata)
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
    if (ec || manifest.batches.empty()) {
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
    writer.Key("batchIntegrity");
    writer.String("SHA-256 of every staged media_out_*.json file; consumers must match the complete set.");
    writer.Key("archivePolicy");
    writer.String(archiveFlacMetadata
        ? "Enabled: exact native FLAC metadata bytes only; non-native formats are listed as unsupported."
        : "Disabled: no byte-exact metadata archives were created.");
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
    const ScanBatchFingerprints* verifiedBatchFingerprints = nullptr)
{
    const auto path = inputDirectory / "scan-manifest.json";
    std::error_code ec;
    const auto status = fs::symlink_status(path, ec);
    if (ec == std::errc::no_such_file_or_directory ||
        (!ec && status.type() == fs::file_type::not_found)) {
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
        const auto archivePath = inputDirectory / pathFromUtf8(archive.file);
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

bool archiveBatchMetadata(const MediaAlbumListPtr& albums, const fs::path& libraryRoot,
    const fs::path& stagedDirectory, ScanManifestData& manifest,
    std::vector<ScanDiagnostic>& diagnostics)
{
    for (const auto& album : *albums) {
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
            std::string format = track.catalogRecord->format;
            std::ranges::transform(format, format.begin(), [](unsigned char ch) {
                return static_cast<char>(std::tolower(ch));
            });
            if (extension != ".flac" || format != "flac") {
                const auto unsupported = format.empty() ? extension : format;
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
            const auto archiveName = "scan_metadata_" + *pathHash + ".flac-metadata";
            const auto stagedArchive = stagedDirectory / archiveName;
            bool preparedInput = false;
            if (!FlacMetadata::Save(source, stagedArchive, MetadataSidecarFormat::Binary,
                    "", {}, preparedInput) || preparedInput ||
                !FlacMetadata::Verify(source, stagedArchive, MetadataSidecarFormat::Binary)) {
                return fail("Native FLAC metadata archive creation or verification failed.");
            }
            std::error_code ec;
            const auto size = fs::file_size(stagedArchive, ec);
            const auto digest = ec ? std::nullopt : sha256File(stagedArchive);
            if (ec || !digest) return fail("Cannot inventory the verified metadata archive.");
            manifest.archives.push_back({ sourcePath, archiveName, size, *digest });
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
    ScanDiscoveryCounts discovery;
    std::size_t albumsSerialized{ 0 };
    std::size_t tracksSerialized{ 0 };
    std::size_t batchesStaged{ 0 };
    std::size_t batchesInstalled{ 0 };
    std::vector<ScanDiagnostic> diagnostics;
    std::int64_t durationMs{ 0 };
};

std::string serializeScanReport(const ScanReport& report)
{
    rapidjson::StringBuffer buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    writer.StartObject();
    writer.Key("schemaVersion");
    writer.Int(2);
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

bool installGeneratedFiles(const fs::path& stagedDirectory, const fs::path& targetDirectory)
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

    const fs::path backupDirectory = uniqueSiblingPath(targetDirectory, ".backup-");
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
            fs::rename(backupDirectory / previous.filename(), previous, rollbackError);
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
        fs::rename(previous, backupDirectory / previous.filename(), ec);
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
    std::size_t records = 0;
    for (auto& [batch, files] : batches) {
        std::sort(files.begin(), files.end());
        AlbumCollection collection;
        auto albums = std::make_shared<DirectoryContentEntryList>();
        bool usable = true;
        for (const auto& file : files) {
            const auto loaded = collection.LoadAlbumsFromJSON(file);
            if (!loaded) {
                usable = false;
                break;
            }
            albums->insert(albums->end(), loaded->begin(), loaded->end());
        }
        if (!usable || !collection.ReassembleAlbums(albums)) {
            spdlog::warn("Ignoring unreadable scan checkpoint batch '{}'.", batch);
            continue;
        }
        std::vector<std::pair<std::string, MediaRecord>> batchRecords;
        for (const auto& album : *albums) {
            for (const auto& track : album.trackList) {
                if (!track.catalogRecord || !track.libraryRoot ||
                    fs::absolute(*track.libraryRoot).lexically_normal() != normalizedRoot) {
                    usable = false;
                    break;
                }
                batchRecords.emplace_back(pathToUtf8(fs::absolute(album.path.path() / track.trackPath)
                    .lexically_normal()), *track.catalogRecord);
            }
        }
        if (!usable) {
            spdlog::warn("Ignoring scan checkpoint batch '{}' of a different library.", batch);
            continue;
        }
        for (auto& [key, record] : batchRecords) {
            cache.insert_or_assign(std::move(key), std::move(record));
            ++records;
        }
    }
    for (const auto& [relative, json] : Jobs::LoadJournal(jobId, true).scanned) {
        const auto source = pathFromUtf8(relative);
        if (source.empty() || source.has_root_path() ||
            std::ranges::any_of(source, [](const auto& component) { return component == ".."; })) continue;
        rapidjson::Document document;
        document.Parse(json.c_str(), json.size());
        if (document.HasParseError()) continue;
        if (auto record = ParseMediaRecord(document)) {
            cache.insert_or_assign(pathToUtf8((normalizedRoot / source).lexically_normal()), std::move(*record));
            ++records;
        }
    }
    return records;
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
    std::string name;
    fs::path sourcePath;
    fs::path catalogPath;
    std::string status;
    std::string reason;
    std::string scanId;
    std::string contentKey;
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

bool scanJobTargetsCatalog(const fs::path& sourcePath, const fs::path& catalogPath)
{
    if (sourcePath.empty() && catalogPath.empty()) return false;
    const auto sourceKey = sourcePath.empty() ? std::string{} : normalizedCatalogPath(sourcePath);
    const auto catalogKey = catalogPath.empty() ? std::string{} : normalizedCatalogPath(catalogPath);
    for (const auto& job : Jobs::ListRecords()) {
        if (job.operation != "scan" ||
            (job.status != "running" && job.status != "paused" && job.status != "interrupted" &&
                job.status != "failed")) {
            continue;
        }
        if ((!sourceKey.empty() && !job.input.empty() &&
                normalizedCatalogPath(pathFromUtf8(job.input)) == sourceKey) ||
            (!catalogKey.empty() && !job.output.empty() &&
                normalizedCatalogPath(pathFromUtf8(job.output)) == catalogKey)) {
            return true;
        }
    }
    return false;
}

bool scanReportCompleted(const fs::path& catalogPath)
{
    const auto path = catalogPath / "scan-report.json";
    std::error_code ec;
    const auto status = fs::symlink_status(path, ec);
    if (ec == std::errc::no_such_file_or_directory ||
        (!ec && status.type() == fs::file_type::not_found)) {
        return true;
    }
    if (ec || !fs::is_regular_file(status)) return false;
    std::ifstream input(path, std::ios::binary);
    if (!input) return false;
    rapidjson::Document report;
    rapidjson::IStreamWrapper stream(input);
    report.ParseStream(stream);
    return !report.HasParseError() && report.IsObject() && report.HasMember("status") &&
        report["status"].IsString() && std::string_view(report["status"].GetString(),
            report["status"].GetStringLength()) == "completed";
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

CatalogInventoryEntry inspectCatalog(
    const std::string& name, const fs::path& sourcePath, const fs::path& catalogPath, bool active,
    const fs::path& outputRoot, bool reportProgress = false)
{
    CatalogInventoryEntry entry{ name, sourcePath, catalogPath, "not-scanned", {}, {}, {}, active };
    std::error_code ec;
    const auto directoryStatus = fs::symlink_status(catalogPath, ec);
    const bool catalogDirectoryExists = !ec && fs::is_directory(directoryStatus);
    if (ec && ec != std::errc::no_such_file_or_directory) {
        entry.status = "invalid";
        entry.reason = "Cannot inspect catalog directory: " + ec.message();
        return entry;
    }

    if (scanJobTargetsCatalog(sourcePath, catalogPath)) {
        entry.status = "scanning";
        entry.reason = "A scan for this collection is still running, paused, interrupted or failed.";
        return entry;
    }

    if (!catalogDirectoryExists) {
        const auto legacyDirectory = outputRoot / pathFromUtf8(name);
        const auto legacyFiles = findJsonFiles(legacyDirectory);
        if (!legacyFiles.empty()) {
            entry.catalogPath = legacyDirectory;
            entry.status = "legacy";
            entry.reason = "This catalog has no trusted scan manifest; run option 2 to rebuild it.";
            return entry;
        }
        if (sourcePath.empty() || !fs::is_directory(sourcePath, ec) || ec) {
            entry.status = "source-missing";
            entry.reason = "The configured source folder is missing or inaccessible.";
        }
        else {
            entry.reason = "Run option 2 to scan this collection.";
        }
        return entry;
    }

    if (sourcePath.empty() || !fs::is_directory(sourcePath, ec) || ec) {
        entry.status = "source-missing";
        entry.reason = "The configured source folder is missing or inaccessible.";
        return entry;
    }

    const auto files = findJsonFiles(catalogPath);
    if (files.empty()) {
        entry.status = "invalid";
        entry.reason = "The catalog folder has no generated JSON batches.";
        return entry;
    }
    for (const auto& file : files) {
        const auto fileStatus = fs::symlink_status(file, ec);
        if (ec || !fs::is_regular_file(fileStatus)) {
            entry.status = "invalid";
            entry.reason = "A catalog batch is not a regular file.";
            return entry;
        }
    }
    if (!scanReportCompleted(catalogPath)) {
        entry.status = "invalid";
        entry.reason = "The most recent scan report is missing, invalid or not completed.";
        return entry;
    }

    ScanManifestData manifest;
    const auto manifestPath = catalogPath / "scan-manifest.json";
    const auto manifestStatus = fs::symlink_status(manifestPath, ec);
    const bool hasManifest = !ec && fs::is_regular_file(manifestStatus);
    if (!hasManifest) {
        entry.status = "legacy";
        entry.reason = "This catalog has no trusted scan manifest; run option 2 to rebuild it.";
        return entry;
    }
    if (!parseScanManifest(manifestPath, manifest)) {
        entry.status = "invalid";
        entry.reason = "The scan manifest is invalid.";
        return entry;
    }
    const auto manifestDigest = sha256File(manifestPath);
    if (!manifestDigest) {
        entry.status = "invalid";
        entry.reason = "The scan manifest could not be fingerprinted.";
        return entry;
    }

    AlbumCollection collection;
    auto albums = std::make_shared<DirectoryContentEntryList>();
    ScanBatchFingerprints batchFingerprints;
    std::unique_ptr<RunLogging::PhaseProgress> batchProgress;
    if (reportProgress) {
        batchProgress = std::make_unique<RunLogging::PhaseProgress>(
            "Reading catalog batches", files.size(), "batches", "", "catalog.inventory.batches");
        batchProgress->SetDetail(name);
    }
    for (const auto& file : files) {
        std::ifstream input(file, std::ios::binary);
        std::ostringstream buffer;
        if (input) buffer << input.rdbuf();
        if (!input || input.bad() || !buffer) {
            entry.status = "invalid";
            entry.reason = "A catalog batch could not be read.";
            return entry;
        }
        const auto contents = std::move(buffer).str();
        const auto digest = sha256Text(contents);
        if (!digest) {
            entry.status = "invalid";
            entry.reason = "A catalog batch could not be fingerprinted.";
            return entry;
        }
        std::unique_ptr<RunLogging::PhaseProgress> albumProgress;
        std::function<void(size_t, size_t)> onAlbumProgress;
        if (reportProgress) {
            onAlbumProgress = [&](size_t completed, size_t total) {
                if (!albumProgress) {
                    albumProgress = std::make_unique<RunLogging::PhaseProgress>(
                        "Reading catalog album records", total, "album records", "", "catalog.inventory.albums");
                    albumProgress->SetDetail(name);
                }
                if (completed > 0) albumProgress->Advance();
            };
        }
        auto chunk = collection.LoadAlbumsFromJSON(file, contents, onAlbumProgress);
        if (albumProgress) albumProgress->Finish(chunk != nullptr);
        if (!chunk) {
            entry.status = "invalid";
            entry.reason = "A catalog batch could not be loaded.";
            return entry;
        }
        batchFingerprints.emplace(pathToUtf8(file.filename()),
            ScanBatchFingerprint{ static_cast<std::uintmax_t>(contents.size()), *digest });
        albums->insert(albums->end(),
            std::make_move_iterator(chunk->begin()), std::make_move_iterator(chunk->end()));
        if (batchProgress) batchProgress->Advance();
    }
    if (batchProgress) {
        batchProgress->Finish();
        batchProgress.reset();
    }
    if (!validateScanManifest(catalogPath, files, albums.get(), &batchFingerprints) ||
        !collection.ReassembleAlbums(albums) ||
        !scanReportCompleted(catalogPath)) {
        entry.status = "invalid";
        entry.reason = "The catalog batches or scan manifest failed validation.";
        return entry;
    }
    for (const auto& album : *albums) {
        for (const auto& track : album.trackList) {
            if (track.catalogRecord &&
                (!track.catalogRecord->sampleRateHz || !track.catalogRecord->channels)) {
                entry.status = "invalid";
                entry.reason = "A catalog track is missing required audio properties.";
                return entry;
            }
        }
    }
    entry.status = "ready";
    entry.scanId = manifest.id;
    entry.contentKey = *manifestDigest;
    entry.albumCount = albums->size();
    for (const auto& album : *albums) entry.trackCount += album.trackList.size();
    entry.reason = "Complete catalog validated.";
    return entry;
}

std::vector<CatalogInventoryEntry> catalogInventory(
    const fs::path& outputRoot, const std::vector<MediaDirectoryElement>& libraries, bool reportProgress = false)
{
    std::vector<CatalogInventoryEntry> entries;
    std::unique_ptr<RunLogging::PhaseProgress> discovery;
    if (reportProgress) {
        discovery = std::make_unique<RunLogging::PhaseProgress>(
            "Discovering catalog collections", std::nullopt, "collections", "", "catalog.inventory.discovery");
    }
    auto resolution = resolveConfiguredCatalogs(outputRoot, libraries);
    if (discovery) {
        discovery->Finish();
        discovery.reset();
    }
    std::unique_ptr<RunLogging::PhaseProgress> progress;
    if (reportProgress) {
        progress = std::make_unique<RunLogging::PhaseProgress>(
            "Checking catalog collections", resolution.configured.size() + resolution.unclaimed.size(),
            "collections", "", "catalog.inventory");
    }
    for (const auto& configured : resolution.configured) {
        if (progress) progress->SetDetail(configured.name);
        entries.push_back(inspectCatalog(
            configured.name, configured.sourcePath, configured.catalogPath, configured.active, outputRoot,
            reportProgress));
        if (progress) progress->Advance();
    }
    for (const auto& directory : resolution.unclaimed) {
        if (progress) progress->SetDetail(pathToUtf8(directory.filename()));
        if (!findJsonFiles(directory).empty()) {
            auto orphan = inspectCatalog(pathToUtf8(directory.filename()), {}, directory, false, outputRoot);
            orphan.sourcePath = scanReportSourceRoot(directory);
            orphan.status = "orphan";
            orphan.reason = "No configured collection uses this catalog folder; it can be removed.";
            entries.push_back(std::move(orphan));
        }
        if (progress) progress->Advance();
    }
    std::ranges::stable_sort(entries, {}, &CatalogInventoryEntry::name);
    if (progress) progress->Finish();
    return entries;
}

void writeCatalogInventoryRecord(std::ostream& output, const CatalogInventoryEntry& entry)
{
    const auto sourcePath = pathToUtf8(entry.sourcePath);
    const auto catalogPath = pathToUtf8(entry.catalogPath);
    rapidjson::StringBuffer buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    writer.StartObject();
    writer.Key("name"); writer.String(entry.name.data(), static_cast<rapidjson::SizeType>(entry.name.size()));
    writer.Key("sourcePath"); writer.String(sourcePath.data(), static_cast<rapidjson::SizeType>(sourcePath.size()));
    writer.Key("catalogPath"); writer.String(catalogPath.data(), static_cast<rapidjson::SizeType>(catalogPath.size()));
    writer.Key("status"); writer.String(entry.status.data(), static_cast<rapidjson::SizeType>(entry.status.size()));
    writer.Key("reason"); writer.String(entry.reason.data(), static_cast<rapidjson::SizeType>(entry.reason.size()));
    writer.Key("scanId"); writer.String(entry.scanId.data(), static_cast<rapidjson::SizeType>(entry.scanId.size()));
    writer.Key("contentKey"); writer.String(entry.contentKey.data(), static_cast<rapidjson::SizeType>(entry.contentKey.size()));
    writer.Key("active"); writer.Bool(entry.active);
    writer.Key("albumCount"); writer.Uint64(entry.albumCount);
    writer.Key("trackCount"); writer.Uint64(entry.trackCount);
    writer.EndObject();
    output.write(buffer.GetString(), static_cast<std::streamsize>(buffer.GetSize()));
    output.put('\n');
}

bool isRemovableCatalogFile(const std::string& name)
{
    auto lower = name;
    std::ranges::transform(lower, lower.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return isSafeManifestBatchName(lower) || isSafeManifestArchiveName(name) ||
        name == "scan-manifest.json" || name == "scan-report.json";
}

// Deletes an orphan catalog folder: generated output only, never a configured collection or source.
bool removeOrphanCatalog(const fs::path& outputRoot, const std::vector<MediaDirectoryElement>& libraries,
    const fs::path& requested, std::string& error)
{
    if (outputRoot.empty()) {
        error = "Set OutDirectory in the configuration file or pass outputDirectory.";
        return false;
    }
    const auto resolution = resolveConfiguredCatalogs(outputRoot, libraries);
    const auto requestedKey = normalizedCatalogPath(scanOutputIoPath(requested));
    const auto match = std::ranges::find_if(resolution.unclaimed, [&](const fs::path& folder) {
        return normalizedCatalogPath(folder) == requestedKey;
    });
    if (match == resolution.unclaimed.end()) {
        error = std::ranges::any_of(resolution.configured, [&](const ResolvedCatalog& entry) {
                return normalizedCatalogPath(entry.catalogPath) == requestedKey;
            }) ? "The catalog belongs to a configured collection and cannot be removed."
               : "The path is not an orphan catalog folder under catalog-json.";
        return false;
    }
    const auto directory = *match;
    if (scanJobTargetsCatalog({}, directory)) {
        error = "A scan job still targets this catalog; resume or dismiss it first.";
        return false;
    }
    const auto directoryKey = normalizedCatalogPath(directory);
    for (const auto& library : libraries) {
        if (library.mediaPath.empty()) continue;
        const auto sourceKey = catalogSourceKey(pathFromUtf8(library.mediaPath));
        if (isSameOrChildPath(pathFromUtf8(directoryKey), pathFromUtf8(sourceKey)) ||
            isSameOrChildPath(pathFromUtf8(sourceKey), pathFromUtf8(directoryKey))) {
            error = "The catalog folder overlaps a configured source library.";
            return false;
        }
    }

    std::vector<fs::path> files;
    std::error_code ec;
    for (fs::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code entryError;
        const auto name = pathToUtf8(it->path().filename());
        if (it->is_symlink(entryError) || entryError || !it->is_regular_file(entryError) || entryError ||
            !isRemovableCatalogFile(name)) {
            error = "The catalog folder contains '" + name + "', which is not generated catalog output.";
            return false;
        }
        files.push_back(it->path());
    }
    if (ec) {
        error = "Cannot read the catalog folder: " + ec.message();
        return false;
    }
    for (const auto& file : files) {
        if (!fs::remove(file, ec) && ec) {
            error = "Cannot delete '" + pathToUtf8(file.filename()) + "': " + ec.message();
            return false;
        }
    }
    if (!fs::remove(directory, ec) && ec) {
        error = "Cannot delete the catalog folder: " + ec.message();
        return false;
    }
    spdlog::info("Removed orphan catalog folder '{}' ({} files).", pathToUtf8(directory), files.size());
    return true;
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
    std::size_t movedAlbums{ 0 };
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
        if (movedAlbums || skippedDuplicatePairs) {
            std::cout << "  Albums copied to quarantine: " << movedAlbums
                << "; pairs skipped after quarantine: " << skippedDuplicatePairs << '\n';
        }
        if (!started) {
            std::cout << "  No action was started.\n";
        }
        else if (!pausedJob.empty()) {
            std::cout << "  Paused job " << pausedJob << ". Completed outputs are verified and kept.\n"
                "  Continue with menu option 8 (Unfinished work) or: AudioLibraryToolkit resume " << pausedJob << '\n';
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

MenuConfirmation ReadManualSetting(const char* prompt, std::string& response)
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
    std::transform(response.begin(), response.end(), response.begin(),
        [](unsigned char character) { return static_cast<char>(std::toupper(character)); });
    if (response == "BACK") {
        std::cout << "Back to menu. No action was started.\n";
        return MenuConfirmation::Back;
    }
    if (response == "EXIT") {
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
            if (response.empty() || response == "NO") {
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
    const auto downmix = readBoolean(
        "Allow multichannel audio to be downmixed to stereo [NO] (YES/NO): ", options.downmixToStereo);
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
    std::cout << "\nThe output already contains planned destinations. UPDATE keeps destinations that are not older\n"
        "than their source, converts new or changed files and replaces outdated ones; sources stay unchanged.\n";
    std::string response;
    choice = ReadManualSetting("Type UPDATE to continue in update mode, or press Enter to stop: ", response);
    return choice == MenuConfirmation::Run && response == "UPDATE";
}

fs::path absoluteDisplayPath(const fs::path& path)
{
    return fs::absolute(path).lexically_normal();
}

const char* sidecarFormatName(MetadataSidecarFormat format)
{
    return format == MetadataSidecarFormat::Json ? "JSON (.flac-metadata.json)" :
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

MenuConfirmation ConfigureMenuScanArchives(bool& enabled)
{
    std::cout << "\nScan settings: Enter keeps the configured default; BACK returns to the menu; EXIT quits.\n";
    for (;;) {
        std::string response;
        const std::string prompt = std::string("Export byte-exact FLAC metadata archives [") +
            (enabled ? "YES" : "NO") + "] (YES/NO): ";
        const auto choice = ReadManualSetting(prompt.c_str(), response);
        if (choice != MenuConfirmation::Run) {
            return choice;
        }
        if (response.empty()) {
            return MenuConfirmation::Run;
        }
        if (response == "YES" || response == "NO") {
            enabled = response == "YES";
            return MenuConfirmation::Run;
        }
        std::cout << "Invalid selection. Enter YES or NO.\n";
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
    for (const auto& plan : plans) totalFiles += plan.audio.size() + plan.companions.size();
    RunLogging::PhaseProgress overallProgress("Conversion overall", totalFiles,
        "files", "", "conversion.execution");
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
    if (libraries.empty()) {
        spdlog::error("No active media libraries configured for repair.");
        return 1;
    }

    bool overwrite = false;
    for (;;) {
        std::string response;
        const auto choice = ReadManualSetting(
            "Overwrite existing repair output [NO] (YES/NO), or type CATEGORIES to change checks first: ", response);
        if (choice != MenuConfirmation::Run) return cancelledMenuResult(choice);
        if (response == "CATEGORIES") {
            const auto selection = ConfigureRepairCategories(categories);
            if (selection != MenuConfirmation::Run) return cancelledMenuResult(selection);
            std::cout << "  " << RepairCategoryOptions::Summary(categories) << '\n';
            continue;
        }
        if (response.empty() || response == "NO") break;
        if (response == "YES") {
            overwrite = true;
            break;
        }
        std::cout << "Invalid selection. Enter YES, NO or CATEGORIES.\n";
    }
    bool removeId3v1 = false;
    if (categories.metadata != RepairIntegrity::Mode::Fix) {
        std::cout << "  ID3v1 removal is unavailable unless metadata is in fix mode. Keep NO.\n";
    }
    for (;;) {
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
    const auto rules = RepairIntegrity::EffectiveRules(categories, {}, removeId3v1);
    summary.outputDescription = RepairCategoryOptions::Summary(categories);

    std::vector<AudioRepair::Plan> plans;
    plans.reserve(libraries.size());
    for (const auto& library : libraries) {
        const fs::path source = pathFromUtf8(library.mediaPath);
        const fs::path name = pathFromUtf8(library.mediaName && !library.mediaName->empty()
            ? *library.mediaName : directoryNameUtf8(source));
        if (name.empty() || name == "." || name == ".." || name.has_root_path() || name.has_parent_path()) {
            spdlog::error("Library name must be a single directory name: '{}'.", pathToUtf8(name));
            return 1;
        }
        AudioRepair::Plan plan;
        const auto target = OutputLayout::Repair(outputRoot, name);
        if (!ApplicationServiceOperations::ValidateRepairOutput(target, libraries)) return 1;
        if (AudioRepair::Prepare(source, target, overwrite, rules, plan, plan.workers, false, categories) != 0) return 1;
        summary.outputs.push_back(absoluteDisplayPath(target));
        std::cout << "\nOperation preview: validate and repair FLAC/MP3\n"
            << "  " << RepairCategoryOptions::Summary(categories) << '\n'
            << "  Input: " << pathToUtf8(plan.input) << '\n'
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
    std::cout << "Choose 8 (Unfinished work) to resume without losing completed files.\n";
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
        if (result == 3) std::cout << "Paused again; choose 8 later to continue.\n";
        return result == 3 ? 0 : result;
    }
}

// ScanFolderAndCreateJSON result when a scan job paused at a batch boundary (nothing was published).
constexpr int ScanPausedResult = 2;
using ScanJobFactory = std::function<Jobs::JobBinding(const MediaDirectoryElement&)>;

int ScanFolderAndCreateJSON(std::vector<MediaDirectoryElement> mediaDirectoryList, bool bIncludeMetadata,
    const fs::path& outputRoot, bool archiveFlacMetadata, bool preview = false,
    ManualOperationSummary* summary = nullptr, bool fullRescan = false, const ScanJobFactory& jobFor = {})
{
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
                << (archiveFlacMetadata ? "enabled" : "disabled") << '\n'
                << "  Previous manifest-owned archives will be "
                << (archiveFlacMetadata ? "replaced or retired" : "removed")
                << " after a successful scan.\n"
                << "  Overwrite: generated JSON and manifest; databases and sources unchanged.\n";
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
        archiveFlacMetadata ? "enabled" : "disabled");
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
        const fs::path targetDirectory = fs::absolute(OutputLayout::Catalog(outputRoot, libraryName), ec);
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
        ScanReport scanReport;
        scanReport.runId = std::to_string(
            std::chrono::system_clock::now().time_since_epoch().count());
        scanReport.status = "failed";
        scanReport.scanTier = AppSettingsJson::AppSetting()->ScanTier;
        scanReport.sourceRoot = pathToUtf8(libraryIoPath);
        scanReport.outputDirectory = pathToUtf8(targetDirectory);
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
                    targetDirectory, libraryIoPath, scanReport, outputAnchor)) {
                spdlog::error("Scan diagnostics could not be saved to '{}'.",
                    pathToUtf8(targetDirectory / "scan-report.json"));
                scanReport.diagnostics.push_back({
                    std::nullopt, std::nullopt,
                    { "report", "filesystem", DiagnosticCode::ScanReportWriteFailed,
                        DiagnosticSeverity::Error, "Could not install the scan report at its normal location." },
                    pathToUtf8(targetDirectory / "scan-report.json")
                });
                writeFallbackScanReport(scanReport, mediaDirectoryList);
            }
        };
        const auto settings = AppSettingsJson::AppSetting();
        const bool useIncrementalCache = settings->Incremental && !fullRescan;
        RunLogging::PhaseProgress cacheProgress("Scan cache preparation", std::nullopt,
            "records", "Reading previous catalog", "scan.preparation");
        auto cachedRecords = useIncrementalCache
            ? loadCatalogCache(targetDirectory, libraryIoPath)
            : std::map<std::string, MediaRecord>{};
        if (useIncrementalCache) {
            spdlog::info("Incremental scan cache contains {} catalog record(s).",
                cachedRecords.size());
        }
        // Persistent scan job (F-014): checkpoints completed work without publishing a partial catalog.
        const Jobs::JobBinding job = jobFor ? jobFor(mediaEntry) : Jobs::JobBinding{};
        std::size_t checkpointRecords = 0;
        if (!job.id.empty() && job.resume) {
            checkpointRecords = loadScanCheckpoint(job.id, libraryIoPath, cachedRecords);
            spdlog::info("Resuming scan job {}: reusing {} checkpointed track record(s).",
                job.id, checkpointRecords);
        }
        cacheProgress.Finish();
        const auto* metadataCache = useIncrementalCache || checkpointRecords != 0 ? &cachedRecords : nullptr;
        Jobs::JobRun jobRun;
        std::optional<Jobs::ScopedJobActivity> jobActivity;
        std::size_t checkpointBatches = 0;
        bool paused = false;
        bool discoveryStoppedEarly = false;
        fs::path stagingRoot;
        try {
            stagingRoot = makeScanStagingDirectory(libraryIoPath);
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
            writeFailureReport(nullptr);
            return 1;
        }
        catch (const std::exception& error) {
            spdlog::error("Cannot create scan staging directory: {}", error.what());
            scanReport.diagnostics.push_back({
                std::nullopt,
                std::nullopt,
                { "discovery", "filesystem", DiagnosticCode::ScanStagingFailed, DiagnosticSeverity::Error, error.what() }
            });
            writeFailureReport(nullptr);
            return 1;
        }
        const auto cleanupStaging = [&] {
            std::error_code cleanupError;
            fs::remove_all(stagingRoot, cleanupError);
            if (cleanupError) {
                spdlog::warn("Cannot clean scan staging directory '{}': {}",
                    pathToUtf8(stagingRoot), cleanupError.message());
            }
        };
        const fs::path stagedDirectory = stagingRoot / libraryName;
        fs::create_directories(stagedDirectory, ec);
        if (ec) {
            spdlog::error("Cannot create staging directory '{}': {}", pathToUtf8(stagedDirectory), ec.message());
            scanReport.diagnostics.push_back({
                std::nullopt,
                std::nullopt,
                { "serialization", "filesystem", DiagnosticCode::StagingDirectoryFailed, DiagnosticSeverity::Error, ec.message() },
                pathToUtf8(stagedDirectory), ec.value(), ec.category().name()
            });
            writeFailureReport(nullptr);
            cleanupStaging();
            return 1;
        }

        AlbumCollection ac;
        ScanManifestData scanManifest;
        scanManifest.id = scanReport.runId;
        int count = 0;
        std::size_t processedAlbums = 0;
        std::unique_ptr<RunLogging::PhaseProgress> metadataProgress;
        try {
            if (!job.id.empty()) {
                std::string jobError;
                if (!jobRun.Begin(job, "scan", libraryIoPath, targetDirectory,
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
                        });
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
                }
                ac.SortAlbums(albumListPtr, { { SortBy::AlbumArtist, true } });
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
                    throw std::runtime_error("Failed to write an album JSON file.");
                }
                if (metadataProgress) metadataProgress->SetDetail("Serializing catalog and archiving metadata");
                if (archiveFlacMetadata && !archiveBatchMetadata(
                        albumListPtr, libraryIoPath, stagedDirectory,
                        scanManifest, scanReport.diagnostics)) {
                    throw std::runtime_error("Failed to create a verified native FLAC metadata archive.");
                }
                if (jobRun.Active()) {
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
            if (preview) {
                scanReport.discovery.skippedDepthFolders =
                    std::move(preparedDiscovery[libraryIndex].skippedDepthFolders);
                for (const auto& albums : preparedAlbums[libraryIndex]) {
                    scanReport.discovery.albums += albums->size();
                    for (const auto& album : *albums) {
                        scanReport.discovery.tracks += album.trackList.size();
                    }
                }
                for (const auto& albums : preparedAlbums[libraryIndex]) {
                    // Pause only when another batch remains, so a paused job always has work left.
                    if (pauseRequested()) {
                        paused = true;
                        break;
                    }
                    writeBatch(albums);
                    if (paused) break;
                }
                preparedAlbums[libraryIndex].clear();
            }
            else {
                for (auto albums : ac.LoadAlbumsCo(
                    libraryIoPath, false, settings->AlbumsSplitThreshold, &scanReport.discovery,
                    pauseRequested, &discoveryStoppedEarly, job.resume)) {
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
        if (count == 0) {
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
        RunLogging::PhaseProgress publication("Scan manifest and publication", std::nullopt,
            "outputs", "", "scan.publication");
        if (!writeScanManifest(stagedDirectory, scanManifest, archiveFlacMetadata)) {
            scanReport.diagnostics.push_back({
                std::nullopt, std::nullopt,
                { "manifest", "filesystem", DiagnosticCode::ScanManifestInvalid,
                    DiagnosticSeverity::Error, "Could not write a complete scan manifest." }
            });
            writeFailureReport(nullptr);
            cleanupStaging();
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
            return 1;
        }
        if (summary) {
            summary->completed += count;
        }
        scanReport.batchesInstalled = scanReport.batchesStaged;
        appendUnscopedFfmpegLogs();
        scanReport.status = "completed";
        scanReport.durationMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - startTime).count();
        if (!installScanReport(
                targetDirectory, libraryIoPath, scanReport, &targetDirectoryAnchor)) {
            spdlog::warn("Scan completed, but its diagnostics report could not be updated.");
            scanReport.diagnostics.push_back({
                std::nullopt, std::nullopt,
                { "report", "filesystem", DiagnosticCode::ScanReportWriteFailed,
                    DiagnosticSeverity::Error, "Could not install the scan report at its normal location." },
                pathToUtf8(targetDirectory / "scan-report.json")
            });
            writeFallbackScanReport(scanReport, mediaDirectoryList);
        }
        if (!targetDirectoryAnchor.Restore()) {
            spdlog::error("Cannot restore the working directory after scan installation.");
        }
        cleanupStaging();
        jobRun.Finished("completed");
        publication.Finish();
        spdlog::info("Wrote {} JSON part(s) to '{}'; scan took {} ms.",
            count,
            pathToUtf8(targetDirectory),
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - startTime).count());
        ++libraryIndex;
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
        std::size_t jsonFiles = 0;
        std::size_t albums = 0;
        std::size_t tracks = 0;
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
        writer.Key("sourcePath");
        if (collection.sourcePath.empty()) writer.Null();
        else writeJsonString(writer, pathToUtf8(collection.sourcePath));
        writer.Key("jsonFiles"); writer.Uint64(collection.jsonFiles);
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

    auto temporary = reportPath;
    temporary += ".partial";
    std::error_code ec;
    if (fs::exists(temporary, ec) || ec) {
        spdlog::error("Duplicate report temporary file already exists: '{}'.", pathToUtf8(temporary));
        return false;
    }
    {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        file.write(buffer.GetString(), static_cast<std::streamsize>(buffer.GetSize()));
        file.close();
        if (!file) {
            spdlog::error("Cannot write duplicate report '{}'.", pathToUtf8(temporary));
            fs::remove(temporary, ec);
            return false;
        }
    }
    if (fs::exists(reportPath, ec) || ec) {
        spdlog::error("Duplicate report appeared during the run; not overwritten: '{}'.", pathToUtf8(reportPath));
        fs::remove(temporary, ec);
        return false;
    }
    fs::create_hard_link(temporary, reportPath, ec);
    if (ec) {
        spdlog::error("Cannot publish duplicate report without overwriting an existing file '{}': {}",
            pathToUtf8(reportPath), ec.message());
        fs::remove(temporary, ec);
        return false;
    }
    if (!fs::remove(temporary, ec) || ec) {
        spdlog::warn("Duplicate report was published but temporary file '{}' could not be removed.",
            pathToUtf8(temporary));
    }
    spdlog::info("Duplicate report written: '{}'.", pathToUtf8(reportPath));
    return true;
}
}

int ScanFolderProcessJSONAndFindDuplicates(const std::vector<fs::path>& jsonFiles, bool openDuplicateFolders,
    ManualOperationSummary* summary = nullptr, const DuplicateReview::Options* review = nullptr,
    const fs::path& reportPath = {}, const std::vector<fs::path>* quarantinePaths = nullptr)
{
	AlbumCollection albumCollection;
	std::shared_ptr<DirectoryContentEntryList> albumListPtr = std::make_shared<DirectoryContentEntryList>();

    if (jsonFiles.empty()) {
        spdlog::error("No generated album JSON files found.");
        return 1;
    }
    if (!reportPath.empty()) {
        std::error_code ec;
        if (fs::exists(reportPath, ec) || ec) {
            spdlog::error("Duplicate report already exists or cannot be checked; refusing to overwrite: '{}'.",
                pathToUtf8(reportPath));
            return 1;
        }
    }
    struct LibraryInput
    {
        std::vector<fs::path> files;
        DirectoryContentEntryList albums;
    };
    std::map<fs::path, LibraryInput> libraries;
    RunLogging::PhaseProgress loading("Loading catalog JSON", jsonFiles.size(),
        "JSON files loaded", "", "catalog.loading");
    for (const auto& jsonFile : jsonFiles) {
        loading.SetItem({ pathToUtf8(jsonFile.filename()), "Loading JSON",
            std::nullopt, std::nullopt, std::nullopt });
        spdlog::info("Processing: {}", pathToUtf8(jsonFile));
        auto albumListChunk = albumCollection.LoadAlbumsFromJSON(jsonFile);
        if (!albumListChunk) {
            spdlog::error("Failed to load album JSON: {}", pathToUtf8(jsonFile));
            return 1;
        }
        for (const auto& album : *albumListChunk) {
            for (const auto& track : album.trackList) {
                if (track.catalogRecord &&
                    (!track.catalogRecord->sampleRateHz || !track.catalogRecord->channels)) {
                    spdlog::error("Duplicate input has no usable audio properties: '{}'.",
                        pathToUtf8(album.path.path() / track.trackPath));
                    return 1;
                }
            }
        }
        auto& library = libraries[jsonFile.parent_path()];
        library.files.push_back(jsonFile);
        library.albums.insert(library.albums.end(), albumListChunk->begin(), albumListChunk->end());
        loading.Advance();
    }
    loading.Finish();
    RunLogging::PhaseProgress validation("Validating catalog manifests", libraries.size(),
        "libraries validated", "", "catalog.validation");
    DuplicateReportContext reportContext;
    reportContext.createdUtc = Jobs::NowUtc();
    for (const auto& [directory, library] : libraries) {
        if (!validateScanManifest(directory, library.files, &library.albums)) {
            return 1;
        }
        if (!reportPath.empty()) {
            DuplicateReportContext::Collection collection;
            collection.catalogPath = directory;
            collection.sourcePath = scanReportSourceRoot(directory);
            collection.jsonFiles = library.files.size();
            const auto collectionIndex = reportContext.collections.size();
            std::set<std::string> collectionAlbums;
            for (const auto& album : library.albums) {
                if (collection.sourcePath.empty()) {
                    for (const auto& track : album.trackList) {
                        if (track.libraryRoot && !track.libraryRoot->empty()) {
                            collection.sourcePath = *track.libraryRoot;
                            break;
                        }
                    }
                }
                collection.tracks += album.trackList.size();
                // Albums split across JSON batches share a path; count each folder once.
                auto key = pathToUtf8(album.path.path());
                reportContext.albumCollections.emplace(key, collectionIndex);
                collectionAlbums.insert(std::move(key));
            }
            collection.albums = collectionAlbums.size();
            reportContext.collections.push_back(std::move(collection));
        }
        albumListPtr->insert(albumListPtr->end(), library.albums.begin(), library.albums.end());
        validation.Advance();
    }
    if (!albumCollection.ReassembleAlbums(albumListPtr)) {
        return 1;
    }
    validation.Finish();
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
    DuplicateMatcher::Options matchOptions;
    matchOptions.durationTolerancePercent = settings->SizeMatchPercentageThreshold;
    matchOptions.durationToleranceSeconds = settings->DuplicateDurationToleranceSeconds;
    matchOptions.minMatchingTracks = static_cast<std::size_t>((std::max)(1, settings->MinMatchingTracksForDuplicate));
    matchOptions.fuzzyNames = settings->DuplicateFuzzyNames;
    matchOptions.stripEditionText = settings->DuplicateStripEditionText;
    matchOptions.partialMatches = settings->DuplicatePartialMatches;
    matchOptions.partialMinCoverage = settings->DuplicatePartialMinCoverage;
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
        std::vector<bool> movedAlbums(albums.size(), false);
        std::size_t pairNumber = 0;
        const bool useColor = PlatformUtils::EnableConsoleColors();
        for (std::size_t groupIndex = 0; groupIndex < matches.groups.size(); ++groupIndex) {
            const auto& group = matches.groups[groupIndex];
            try {
                std::vector<std::size_t> remaining;
                std::map<std::size_t, std::size_t> positionByAlbum;
                for (const auto album : group.albums) {
                    if (!movedAlbums[album]) {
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
                    if (movedAlbums[pair.first] || movedAlbums[pair.second]) {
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
                        if (movedAlbums[pair.first] || movedAlbums[pair.second]) continue;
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
                        "Non-audio companion files and subfolders are not compared; whole-folder moves include them.\n"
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
                    std::vector<bool> simulatedMoved(paths.size(), false);
                    for (const auto source : selectedPositions) {
                        const auto remainingCount = paths.size() -
                            static_cast<std::size_t>(std::ranges::count(simulatedMoved, true));
                        if (remainingCount <= 1 || simulatedMoved[source]) {
                            RunLogging::ReportDiagnostic({ "duplicate-selection-invalid",
                                "Every album of a duplicate group was selected; at least one album must remain.",
                                pathToUtf8(paths.front()),
                                { "Clear the selection of at least one album in this group and try again.",
                                  "Nothing was copied, moved or removed for this request." }, false });
                            return 1;
                        }
                        if (remainingCount > 2) {
                            std::size_t firstRemaining = paths.size();
                            for (std::size_t index = 0; index < paths.size(); ++index) {
                                if (index != source && !simulatedMoved[index]) {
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
                                    if (next < paths.size() && next != source && !simulatedMoved[next] &&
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
                        simulatedMoved[source] = true;
                    }
                    std::ostringstream scripted;
                    for (const auto selected : selectedPositions) {
                        scripted << selected + 1 << (review->moveSources ? "\nMOVE\n" : "\nCOPY\n");
                    }
                    scripted << '\n';
                    std::istringstream scriptedInput(scripted.str());
                    std::ostringstream scriptedOutput;
                    decision = DuplicateReview::ReviewGroup(paths, directMatches, review->libraryRoots,
                        review->outputRoot, false, scriptedInput, scriptedOutput, review->moveSources);
                    std::cout << scriptedOutput.str();
                    if (decision.action != DuplicateReview::Action::Continue ||
                        decision.movedAlbums.size() != selectedPositions.size()) {
                        spdlog::error("Duplicate review did not apply every selected {} decision.",
                            review->moveSources ? "move" : "quarantine");
                        return 1;
                    }
                }
                else {
                    decision = DuplicateReview::ReviewGroup(paths, directMatches,
                        review->libraryRoots, review->outputRoot, openDuplicateFolders, std::cin, std::cout);
                }
                for (std::size_t i = 0; i < decision.movedAlbums.size(); ++i) {
                    const auto& movedKey = albumKeys[remaining[decision.movedAlbums[i]]];
                    for (std::size_t album = 0; album < albumKeys.size(); ++album) {
                        if (DuplicateReview::IsSameOrChildPath(albumKeys[album], movedKey)) movedAlbums[album] = true;
                    }
                    if (summary) {
                        ++summary->movedAlbums;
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

int ExportJSONToDB(const std::vector<MediaDirectoryElement>& mediaDirectoryList, ManualOperationSummary& summary)
{
    summary.unit = "JSON batches imported";
    auto appSettingPtr = AppSettingsJson::AppSetting();

    AlbumCollection albumCollection;

    struct ImportPlan {
        fs::path database;
        fs::path libraryRoot;
        std::vector<fs::path> json;
    };
    std::vector<ImportPlan> plans;
    std::vector<fs::path> targets;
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
        ImportPlan plan{
            absoluteDisplayPath(normalizedEntry.getMediaDBPath(pathFromUtf8(appSettingPtr->OutDirectory))),
            pathFromUtf8(mediaEntry.mediaPath),
            {}
        };
        summary.outputs.push_back(plan.database);
        for (const auto& json : findJsonFiles(configuredCatalogDirectory(
            pathFromUtf8(appSettingPtr->OutDirectory), name))) {
            plan.json.push_back(absoluteDisplayPath(json));
        }
        std::error_code ec;
        const auto key = fs::weakly_canonical(plan.database, ec);
        if (ec || std::any_of(targets.begin(), targets.end(), [&](const fs::path& other) {
                return isSameOrChildPath(key, other) && isSameOrChildPath(other, key);
            })) {
            spdlog::error("Unresolvable or colliding database output: '{}'.", pathToUtf8(plan.database));
            return 1;
        }
        targets.push_back(key);
        const bool exists = fs::exists(plan.database, ec);
        if (ec || (exists && !fs::is_regular_file(plan.database, ec)) || ec) {
            spdlog::error("Cannot use database output: '{}'.", pathToUtf8(plan.database));
            return 1;
        }
        std::cout << "\nOperation preview: import JSON into SQLite\n"
            << "  JSON input files: " << plan.json.size() << '\n';
        for (const auto& json : plan.json) {
            std::cout << "    Input: " << pathToUtf8(json) << '\n';
        }
        std::cout << "  Output: " << pathToUtf8(plan.database)
            << "\n  Database: " << (exists ? "existing records will be updated" : "new file")
            << "\n  Overwrite: imported records; source audio and JSON unchanged.\n";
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
    const auto confirmation = ConfirmPreview();
    if (confirmation != MenuConfirmation::Run) {
        return cancelledMenuResult(confirmation);
    }
    summary.Start();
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
        if (!validateScanManifest(plan.json.front().parent_path(), plan.json, albums.get())) {
            return 1;
        }
        if (!albumCollection.ReassembleAlbums(albums)) {
            return 1;
        }
        albumCollection.SortAlbums(albums, { { SortBy::AlbumName, true } });
        if (!albumCollection.ExportToDatabase(albums, plan.database, plan.libraryRoot)) {
            return 1;
        }
        summary.completed += plan.json.size();
    }

    return 0;
}

int ImportJsonDirectoryToDatabase(const fs::path& jsonDirectory, const fs::path& outputRoot)
{
    std::error_code ec;
    const fs::path inputDirectory = fs::absolute(jsonDirectory, ec);
    if (ec || !fs::is_directory(inputDirectory, ec) || ec) {
        spdlog::error("JSON input path is not a directory: {}", pathToUtf8(jsonDirectory));
        return 1;
    }
    const auto jsonFiles = findJsonFiles(inputDirectory);
    if (jsonFiles.empty()) {
        spdlog::error("No generated album JSON files found in '{}'.", pathToUtf8(jsonDirectory));
        return 1;
    }

    auto albums = std::make_shared<DirectoryContentEntryList>();
    AlbumCollection albumCollection;
    RunLogging::PhaseProgress loading("Loading catalog JSON", jsonFiles.size(),
        "JSON files loaded", "", "catalog.loading");
    for (const auto& jsonFile : jsonFiles) {
        loading.SetItem({ pathToUtf8(jsonFile.filename()), "Loading JSON",
            std::nullopt, std::nullopt, std::nullopt });
        auto part = albumCollection.LoadAlbumsFromJSON(jsonFile);
        if (!part) {
            spdlog::error("Failed to load album JSON: {}", pathToUtf8(jsonFile));
            return 1;
        }
        albums->insert(albums->end(), part->begin(), part->end());
        loading.Advance();
    }
    loading.Finish();
    RunLogging::PhaseProgress validation("Validating catalog manifests", std::nullopt,
        "libraries", "", "catalog.validation");
    if (!validateScanManifest(inputDirectory, jsonFiles, albums.get())) {
        return 1;
    }
    if (!albumCollection.ReassembleAlbums(albums)) {
        return 1;
    }
    validation.Finish();
    MediaDirectoryElement library{};
    fs::path nameDirectory = inputDirectory.lexically_normal();
    if (nameDirectory.filename().empty() && nameDirectory.has_relative_path()) {
        nameDirectory = nameDirectory.parent_path();
    }
    library.mediaName = directoryNameUtf8(nameDirectory);
    const fs::path databasePath = library.getMediaDBPath(outputRoot);
    spdlog::info("Importing {} JSON file(s) into '{}'.", jsonFiles.size(), pathToUtf8(databasePath));
    return albumCollection.ExportToDatabase(albums, databasePath) ? 0 : 1;
}

int ApplicationServiceOperations::Scan(const fs::path& input, const fs::path& outputRoot,
    bool archiveFlacMetadata, bool fullRescan, const Jobs::JobBinding& job, const std::string& outputName)
{
    fs::path scanRoot = absoluteDisplayPath(input);
    if (scanRoot.filename().empty() && scanRoot.has_relative_path()) {
        scanRoot = scanRoot.parent_path();
    }
    MediaDirectoryElement library{};
    library.mediaPath = pathToUtf8(scanRoot);
    library.mediaName = outputName.empty() ? directoryNameUtf8(scanRoot) : outputName;
    return ScanFolderAndCreateJSON(
        { library }, true, outputRoot, archiveFlacMetadata, false, nullptr, fullRescan,
        [&](const MediaDirectoryElement&) { return job; });
}

int ApplicationServiceOperations::ListCatalogs(const fs::path& outputRoot,
    const std::vector<MediaDirectoryElement>& libraries, std::ostream& output)
{
    for (const auto& entry : catalogInventory(outputRoot, libraries, true)) {
        writeCatalogInventoryRecord(output, entry);
    }
    return output ? 0 : 1;
}

int ApplicationServiceOperations::RemoveCatalog(const fs::path& outputRoot,
    const std::vector<MediaDirectoryElement>& libraries, const fs::path& catalogPath, std::ostream& output)
{
    std::string error;
    const bool removed = removeOrphanCatalog(outputRoot, libraries, catalogPath, error);
    if (!removed) spdlog::error("Cannot remove catalog '{}': {}", pathToUtf8(catalogPath), error);
    const auto path = pathToUtf8(catalogPath);
    rapidjson::StringBuffer buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    writer.StartObject();
    writer.Key("catalogPath"); writer.String(path.data(), static_cast<rapidjson::SizeType>(path.size()));
    writer.Key("removed"); writer.Bool(removed);
    writer.Key("reason"); writer.String(error.data(), static_cast<rapidjson::SizeType>(error.size()));
    writer.EndObject();
    output.write(buffer.GetString(), static_cast<std::streamsize>(buffer.GetSize()));
    output.put('\n');
    return removed && output ? 0 : 1;
}

int ApplicationServiceOperations::FindDuplicates(const fs::path& jsonDirectory, bool openFolders,
    const fs::path& reportPath, const std::vector<fs::path>& quarantinePaths,
    const fs::path& outputRoot, const std::vector<MediaDirectoryElement>& libraries, bool moveSources)
{
    return FindDuplicates(std::vector<fs::path>{ jsonDirectory }, openFolders, reportPath,
        quarantinePaths, outputRoot, libraries, moveSources);
}

int ApplicationServiceOperations::FindDuplicates(const std::vector<fs::path>& jsonDirectories,
    bool openFolders, const fs::path& reportPath, const std::vector<fs::path>& quarantinePaths,
    const fs::path& outputRoot, const std::vector<MediaDirectoryElement>& libraries, bool moveSources)
{
    if (jsonDirectories.empty()) {
        spdlog::error("At least one catalog directory must be selected.");
        return 1;
    }
    std::vector<fs::path> jsonFiles;
    std::set<std::string> seenFiles;
    for (const auto& directory : jsonDirectories) {
        const auto files = findJsonFiles(directory);
        if (files.empty()) {
            spdlog::error("No generated album JSON files found in '{}'.", pathToUtf8(directory));
            return 1;
        }
        for (const auto& file : files) {
            if (seenFiles.insert(normalizedCatalogPath(file)).second) jsonFiles.push_back(file);
        }
    }

    if (!quarantinePaths.empty()) {
        DuplicateReview::Options review{ outputRoot, {}, moveSources };
        for (const auto& configured : resolveConfiguredCatalogs(outputRoot, libraries).configured) {
            if (configured.sourcePath.empty()) continue;
            const auto configuredDirectory = configured.matchedBySource ? configured.catalogPath
                : configuredCatalogDirectory(outputRoot, pathFromUtf8(configured.name));
            const auto configuredKey = normalizedCatalogPath(configuredDirectory);
            if (std::ranges::any_of(jsonDirectories, [&](const fs::path& selected) {
                    return normalizedCatalogPath(scanOutputIoPath(selected)) == configuredKey;
                })) {
                review.libraryRoots.push_back(configured.sourcePath);
            }
        }
        if (review.libraryRoots.empty()) {
            spdlog::error("Duplicate quarantine requires selected catalogs mapped to configured source libraries.");
            return 1;
        }
        if (moveSources) {
            std::cout << "Moving selected duplicate albums to "
                << pathToUtf8(OutputLayout::RemovedDuplicates(outputRoot))
                << " (verified copy, then source removal); catalog JSON and databases will not be updated.\n";
        }
        else {
            std::cout << "Quarantining selected duplicate albums using verified copies; "
                "catalog JSON and databases will not be updated.\n";
        }
        return ScanFolderProcessJSONAndFindDuplicates(
            jsonFiles, false, nullptr, &review, reportPath, &quarantinePaths);
    }
    return ScanFolderProcessJSONAndFindDuplicates(
        jsonFiles, openFolders, nullptr, nullptr, reportPath);
}

int ApplicationServiceOperations::ImportDatabase(const fs::path& jsonDirectory,
    const fs::path& outputRoot)
{
    return ImportJsonDirectoryToDatabase(jsonDirectory, outputRoot);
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

namespace
{
struct MenuEntry {
    char number;
    ConvertActionEnum action;
    const char* label;
    const char* details;
};

constexpr std::array<MenuEntry, 7> MenuEntries{ {
    { '1', ConvertActionEnum::ConverEnum,
        "Convert to FLAC [sources unchanged]",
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
    { '2', ConvertActionEnum::CreateJSONEnum, "Scan directories and create metadata JSON",
        "      Input: audio libraries; reads track tags and technical metadata.\n"
        "      Output: OutDirectory/catalog-json/<mediaName>/media_out_<mediaName>_<part>.json.\n"
        "              scan-report.json and scan-manifest.json; optional byte-exact FLAC archives.\n"
        "      Changes: replaces generated JSON, manifest and prior manifest-owned archives after\n"
        "               a successful scan; a failed scan preserves them and writes diagnostics;\n"
        "               source audio, existing databases and unrelated files are unchanged.\n"
        "      The archive choice defaults to ScanFlacMetadataArchives (normally NO).\n"
        "      <mediaName> defaults to the source folder name; <part> is a numbered batch.\n" },
    { '3', ConvertActionEnum::ProcessJSONEnum, "Find duplicate albums",
        "      Input: choose any complete scanned collections from option 2; source folders\n"
        "             must remain accessible for track metadata/quality comparisons.\n"
        "             Incomplete or unavailable catalogs are shown but cannot be selected.\n"
        "      Output: duplicate reports in the console; opens matching album folders.\n"
        "      Changes: pauses after each pair; an explicitly confirmed choice copies a whole\n"
        "               album to OutDirectory/quarantine; sources are never changed.\n" },
    { '4', ConvertActionEnum::PopulateJsonToDBEnum, "Import metadata JSON into SQLite",
        "      Input: generated JSON from option 2 for each active library.\n"
        "      Output: OutDirectory/catalog-sqlite/<mediaName>/catalog-v2.sqlite.\n"
        "      Changes: creates/updates database records; source audio and JSON are unchanged.\n"
        "               Does not scan audio directly; preview shows the configured filenames.\n" },
    { '6', ConvertActionEnum::ConvertMp3Enum, "Convert FLAC to MP3 [sources unchanged]",
        "      Input: native FLAC files in the active source libraries, recursively.\n"
        "      Output: OutDirectory/converted-mp3/<mediaName>/ with relative paths preserved:\n"
        "              MP3 (LAME VBR quality 0 by default), .mp3.flac-metadata sidecars\n"
        "              (or .json; per MetadataSidecars), and unchanged non-audio companion files.\n"
        "              Folders with audio but no FLAC are skipped and listed in the audit.\n"
        "      Changes: sources unchanged; existing destinations fail unless overwrite is enabled.\n"
        "               Supported tags/pictures/chapters go into ID3v2.4; original metadata\n"
        "               is retained in sidecars. MP3 audio is lossy. Multichannel audio\n"
        "               is rejected unless stereo downmix is explicitly enabled;\n"
        "               44.1/48 kHz retained, other accepted rates become 48 kHz.\n"
        "      Rejects sources below 16-bit / 44.1 kHz or whose depth/rate cannot be verified.\n"
        "      <mediaName> defaults to the source folder name.\n"
        "      Audit: conversion-audit.json lists preservation differences and installation states.\n"
        "             Newly created failed library folders receive an error prefix; existing folders stay.\n"
        "      Prompts configure quality (0-9), stereo downmix and overwrite before preview.\n"
        "      Defaults: VBR 0, no downmix, no overwrite. RUN confirms the selected settings.\n"
        "      Tag issues (empty values, numeric genres, NULs, FLAC-only blocks, ReplayGain) are\n"
        "      offered as choices after preview, once per issue type, unless\n"
        "      TagIssueResolution is \"auto\" (recommended fixes applied).\n" },
    { '7', ConvertActionEnum::RepairEnum, "Validate and repair FLAC/MP3: metadata, integrity, container, decode [sources unchanged]",
        "      Input: .flac and .mp3 files in active libraries, recursively.\n"
        "      Output: OutDirectory/repaired-metadata/<mediaName>; only folders containing a safe repair\n"
        "              are copied, with all files in those folders retained unchanged otherwise.\n"
        "      Metadata and stream integrity support off/detect/fix. Container and strict full decode\n"
        "      support off/detect. Detect only reports findings; integrity fixes require PCM proof.\n"
        "      MP3 stream fixes remove only unframed edge bytes; Xing/Info/VBRI prefixes stay for review.\n"
        "      Audio fixes change file bytes but never decoded audio.\n"
        "      Type CATEGORIES at the overwrite prompt to change the configured modes for this run.\n"
        "      Non-redundant, conflicting or unreadable metadata is left unchanged for manual review.\n"
        "      repair-report.json records findings, applied rules and installation states.\n"
        "      Redundant MP3 ID3v1 removal is opt-in; four workers process files in parallel.\n"
        "      Sources are never modified. Existing destinations fail unless overwrite is enabled.\n"
        "      RUN confirms execution; read/write/verification failures retain the marker and report.\n" },
    { '8', ConvertActionEnum::UnfinishedWorkEnum, "Unfinished work: resume paused or interrupted runs",
        "      Lists conversion and repair runs that were paused (Ctrl+C) or stopped abnormally\n"
        "      (crash, power loss, closed window), with progress and the last file processed.\n"
        "      Resume continues where the run stopped: verified outputs are kept and the file that was\n"
        "      active is redone. Dismiss forgets a run without changing its output folder.\n"
        "      Retry redoes only the files that failed in a finished conversion (update mode).\n"
        "      Resume refuses changed output settings; sources are never modified.\n" }
} };

void ShowActionDetails(const MenuEntry& entry, const RepairIntegrity::Categories& categories)
{
    std::cout << "\n" << entry.number << " - " << entry.label << '\n' << entry.details;
    if (entry.action == ConvertActionEnum::RepairEnum) {
        std::cout << "  " << RepairCategoryOptions::Summary(categories) << '\n';
    }
}
}

ConvertActionEnum GetUserAction(const RepairIntegrity::Categories& categories)
{
    std::cout << "\nSelect run option\n"
        "Uses active configured libraries. Details and a preview follow selection.\n\n";
    for (const auto& entry : MenuEntries) {
        std::cout << "  " << entry.number << " - " << entry.label << '\n';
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
            for (const auto& entry : MenuEntries) {
                ShowActionDetails(entry, categories);
            }
            continue;
        }
        const auto entry = std::find_if(MenuEntries.begin(), MenuEntries.end(),
            [&](const MenuEntry& option) { return option.number == input[0]; });
        if (entry == MenuEntries.end()) {
            std::cout << "Invalid selection. Choose a listed option or 0 to exit.\n";
            continue;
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
    spdlog::debug("Database output: OutDirectory/catalog-sqlite/<mediaName>/catalog-v2.sqlite");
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
        case ConvertActionEnum::ConverEnum: //1
            return ConvertFLACToFLAC(mediaList, pathFromUtf8(appSettingPtr->OutDirectory), summary);

        case ConvertActionEnum::CreateJSONEnum: { //2
            bool archiveFlacMetadata = appSettingPtr->ScanFlacMetadataArchives;
            const auto choice = ConfigureMenuScanArchives(archiveFlacMetadata);
            if (choice != MenuConfirmation::Run) {
                return cancelledMenuResult(choice);
            }
            const auto outputRoot = pathFromUtf8(appSettingPtr->OutDirectory);
            const int result = ScanFolderAndCreateJSON(
                mediaList, true, outputRoot, archiveFlacMetadata, true, &summary, false,
                [&](const MediaDirectoryElement& library) {
                    CommandLineOptions request;
                    request.action = CommandAction::Scan;
                    request.inputPath = library.mediaPath;
                    request.outputName = library.mediaName.value_or("");
                    request.archiveFlacMetadata = archiveFlacMetadata;
                    request.noArchiveFlacMetadata = !archiveFlacMetadata;
                    return ApplicationServices::NewJob(request, outputRoot);
                });
            return result == ScanPausedResult ? 0 : result;
        }

        case ConvertActionEnum::ProcessJSONEnum: //3
        {
            summary.unit = "duplicate pairs processed";
            summary.outputDescription = "console reports and matching album folders (see reports above).";
            DuplicateReview::Options review{ pathFromUtf8(appSettingPtr->OutDirectory), {} };
            const auto entries = catalogInventory(review.outputRoot, appSettingPtr->MediaDirectoryList);
            std::vector<CatalogInventoryEntry> selected;
            const auto selection = SelectDuplicateCatalogs(entries, selected);
            if (selection != MenuConfirmation::Run) {
                return cancelledMenuResult(selection);
            }
            std::vector<fs::path> jsonFiles;
            for (const auto& entry : selected) {
                review.libraryRoots.push_back(absoluteDisplayPath(entry.sourcePath));
                const auto files = findJsonFiles(entry.catalogPath);
                jsonFiles.insert(jsonFiles.end(), files.begin(), files.end());
            }
            if (jsonFiles.empty()) {
                spdlog::error("Selected catalogs changed or became unavailable. Refresh by returning to option 3.");
                return 1;
            }
            for (std::size_t i = 0; i < review.libraryRoots.size(); ++i) {
                for (std::size_t j = i + 1; j < review.libraryRoots.size(); ++j) {
                    std::error_code ec1, ec2;
                    const auto left = fs::weakly_canonical(review.libraryRoots[i], ec1);
                    const auto right = fs::weakly_canonical(review.libraryRoots[j], ec2);
                    if (!ec1 && !ec2 && (DuplicateReview::IsSameOrChildPath(left, right) ||
                            DuplicateReview::IsSameOrChildPath(right, left))) {
                        spdlog::warn("Selected libraries overlap: '{}' and '{}'; albums loaded twice are compared once.",
                            pathToUtf8(review.libraryRoots[i]), pathToUtf8(review.libraryRoots[j]));
                    }
                }
            }
            std::cout << "\nOperation preview: find duplicate albums\n  Selected collections: ";
            for (std::size_t i = 0; i < selected.size(); ++i) {
                std::cout << (i == 0 ? "" : ", ") << selected[i].name;
            }
            std::cout << "\n  JSON input files: " << jsonFiles.size() << '\n';
            for (const auto& json : jsonFiles) {
                std::cout << "    Input: " << pathToUtf8(absoluteDisplayPath(json)) << '\n';
            }
            std::cout << "  Output: console reports and opened matching album folders.\n"
                "  Matches are grouped; review pauses after each group: Enter continues; STOP ends review.\n"
                "  Optional: choose an album number, then type COPY to copy its entire folder to:\n"
                "    " << pathToUtf8(OutputLayout::Quarantine(review.outputRoot)) << "\n"
                "  The last remaining album of a group cannot be quarantined.\n"
                "  Copies are verified; source albums are never modified or deleted, and no destination is\n"
                "  overwritten. Delete reviewed originals yourself if wanted, then run option 2.\n"
                "  Track metadata is read from source folders during comparisons.\n";
            const auto confirmation = ConfirmPreview();
            if (confirmation != MenuConfirmation::Run) {
                return cancelledMenuResult(confirmation);
            }
            summary.Start();
            return ScanFolderProcessJSONAndFindDuplicates(jsonFiles, true, &summary, &review);
        }

        case ConvertActionEnum::PopulateJsonToDBEnum: //4
            return ExportJSONToDB(mediaList, summary);

        case ConvertActionEnum::ExitEnum: //0 or end of input
            return 0;

        case ConvertActionEnum::ConvertMp3Enum: //6
            return ConvertFLACToMP3(mediaList, pathFromUtf8(appSettingPtr->OutDirectory), summary);

        case ConvertActionEnum::RepairEnum: //7
            return RepairConfiguredLibraries(mediaList, pathFromUtf8(appSettingPtr->OutDirectory),
                appSettingPtr->RepairCategories, summary);

        case ConvertActionEnum::UnfinishedWorkEnum: //8
            return ManageUnfinishedWork();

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
    case CommandAction::Scan: return "scan";
    case CommandAction::Duplicates: return "duplicates";
    case CommandAction::ListCatalogs: return "listCatalogs";
    case CommandAction::RemoveCatalog: return "removeCatalog";
    case CommandAction::DatabaseImport: return "db import";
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
