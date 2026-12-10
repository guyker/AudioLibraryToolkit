#include "JobInvocation.h"

#include <vector>

#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include "AppSettings.h"
#include "CommonUtils.h"
#include "JobJournal.h"
#include "WorkerProtocol.h"

namespace
{
namespace fs = std::filesystem;
using JsonWriter = rapidjson::Writer<rapidjson::StringBuffer>;

void writeString(JsonWriter& writer, const char* key, const std::string& value)
{
    writer.Key(key);
    writer.String(value.c_str(), static_cast<rapidjson::SizeType>(value.size()));
}

std::string absoluteUtf8(const fs::path& path)
{
    std::error_code ec;
    const auto absolute = fs::absolute(path, ec);
    return CommonUtils::path_to_utf8((ec ? path : absolute).lexically_normal());
}

const char* tagActionName(Mp3TagIssues::Action action)
{
    switch (action) {
    case Mp3TagIssues::Action::Apply: return "apply";
    case Mp3TagIssues::Action::Alternative: return "alternative";
    case Mp3TagIssues::Action::SkipFiles: return "skipFiles";
    case Mp3TagIssues::Action::Stop: return "stop";
    default: return nullptr;
    }
}

void writeConversion(JsonWriter& writer, const CommandLineOptions& options)
{
    const auto& conversion = options.conversion;
    if (conversion.targetSpecified) writeString(writer, "target", AudioTargetKey(conversion.target));
    if (!conversion.preset.empty()) writeString(writer, "preset", conversion.preset);
    if (conversion.bitrate != -1) { writer.Key("bitrate"); writer.Int(conversion.bitrate); }
    if (conversion.mp3Quality != -1) { writer.Key("mp3Quality"); writer.Int(conversion.mp3Quality); }
    writer.Key("downmixToStereo"); writer.Bool(conversion.downmixToStereo);
    writer.Key("overwrite"); writer.Bool(options.overwrite);
    writer.Key("update"); writer.Bool(conversion.updateExisting);
    if (conversion.updateUnverifiedOutputPolicy != UpdateUnverifiedOutputPolicy::Unspecified) {
        writeString(writer, "unverifiedOutputPolicy",
            UpdateUnverifiedOutputPolicyName(conversion.updateUnverifiedOutputPolicy));
    }
    writer.Key("noMetadataSidecar"); writer.Bool(options.noMetadataSidecar);
    if (options.metadataSidecar) writeString(writer, "metadataSidecar", MetadataSidecarFormatKey(*options.metadataSidecar));
    bool resolutions = false;
    for (const auto kind : Mp3TagIssues::AllKinds) {
        const auto* action = tagActionName(conversion.tagIssues.Get(kind));
        if (!action) continue;
        if (!resolutions) {
            writer.Key("tagIssueResolutions");
            writer.StartObject();
            resolutions = true;
        }
        writeString(writer, Mp3TagIssues::Key(kind), action);
    }
    if (resolutions) writer.EndObject();
    if (conversion.continueOnError) { writer.Key("continueOnError"); writer.Bool(*conversion.continueOnError); }
    if (conversion.maxErrors) { writer.Key("maxErrors"); writer.Uint64(*conversion.maxErrors); }
    if (conversion.playlists) { writer.Key("playlists"); writer.Bool(*conversion.playlists); }
    if (conversion.splitCueSheets) { writer.Key("splitCueSheets"); writer.Bool(*conversion.splitCueSheets); }
    if (conversion.lossySources) writeString(writer, "lossySources", LossySourcePolicyName(*conversion.lossySources));
    if (conversion.replayGain) writeString(writer, "replayGain", ReplayGainModeName(*conversion.replayGain));
    if (conversion.maxArtworkSize) { writer.Key("maxArtworkSize"); writer.Int(*conversion.maxArtworkSize); }
    if (conversion.flacOverrides) {
        writer.Key("flac");
        writer.RawValue(conversion.flacOverrides->c_str(), conversion.flacOverrides->size(), rapidjson::kObjectType);
    }
    if (conversion.jobs != -1) { writer.Key("jobs"); writer.Int(conversion.jobs); }
}

void writeRepair(JsonWriter& writer, const CommandLineOptions& options)
{
    if (!options.repairPaths.empty()) {
        writer.Key("repairPaths"); writer.StartArray();
        for (const auto& path : options.repairPaths) {
            const auto value = path.generic_u8string();
            writer.String(reinterpret_cast<const char*>(value.data()),
                static_cast<rapidjson::SizeType>(value.size()));
        }
        writer.EndArray();
    }
    writer.Key("overwrite"); writer.Bool(options.overwrite);
    writer.Key("removeId3v1"); writer.Bool(options.repairRemoveId3v1);
    if (options.recoverFlac) { writer.Key("recoverFlac"); writer.Bool(true); }
    bool categories = false;
    for (std::size_t i = 0; i < RepairCategoryOptions::Fields.size(); ++i) {
        if (!options.repairCategories.modes[i]) continue;
        if (!categories) {
            writer.Key("repairCategories");
            writer.StartObject();
            categories = true;
        }
        writeString(writer, RepairCategoryOptions::Fields[i].key,
            std::string(RepairIntegrity::ModeName(*options.repairCategories.modes[i])));
    }
    if (categories) writer.EndObject();
    writer.Key("jobs"); writer.Int(static_cast<int>(options.repairJobs));
    if (!options.repairRules.empty()) {
        writer.Key("rules");
        writer.StartArray();
        for (const auto& rule : options.repairRules) writer.String(rule.c_str());
        writer.EndArray();
    }
    if (!options.repairCatalogLibraryId.empty()) {
        writeString(writer, "catalogLibraryId", options.repairCatalogLibraryId);
        writer.Key("catalogFindingCodes");
        writer.StartArray();
        for (const auto& code : options.repairCatalogFindingCodes) writer.String(code.c_str());
        writer.EndArray();
        if (options.repairCatalogGeneration) {
            writer.Key("catalogGeneration");
            writer.Uint64(*options.repairCatalogGeneration);
        }
    }
}

void writeCatalog(JsonWriter& writer, const CommandLineOptions& options)
{
    writer.Key("fullRescan"); writer.Bool(options.fullRescan);
    if (options.scanTierSpecified) {
        writeString(writer, "profile", options.scanTier == "integrity" ? "verify" :
            options.scanTier == "analysis" ? "analyze" : "standard");
    }
    if (options.flacMetadataArchive != MetadataSidecarFormat::None) {
        writeString(writer, "archiveFlacMetadata", MetadataSidecarFormatKey(options.flacMetadataArchive));
    }
    writer.Key("exportJson"); writer.Bool(options.exportCatalogJson);
    writer.Key("allowMassRemoval"); writer.Bool(options.allowMassRemoval);
    if (options.catalogContinueOnError) { writer.Key("continueOnError"); writer.Bool(true); }
    if (options.maxErrors) { writer.Key("maxErrors"); writer.Uint64(*options.maxErrors); }
    if (!options.replacementCatalogs.empty()) {
        writer.Key("replaceCatalogs");
        writer.StartArray();
        for (const auto& replacement : options.replacementCatalogs) {
            writer.StartObject();
            writeString(writer, "libraryId", replacement.libraryUid);
            writer.Key("generation"); writer.Uint64(replacement.generation);
            writer.EndObject();
        }
        writer.EndArray();
        writeString(writer, "backupPath", options.catalogReplacementBackupPath);
    }
    if (!options.catalogGroupOverrides.empty()) {
        writer.Key("groupOverrides");
        writer.StartObject();
        for (const auto& [group, enabled] : options.catalogGroupOverrides) {
            writer.Key(group.c_str());
            writer.Bool(enabled);
        }
        writer.EndObject();
    }
}

void copyMember(rapidjson::Value& target, const rapidjson::Value& source, const char* key,
    rapidjson::Document::AllocatorType& allocator)
{
    if (!source.IsObject() || !source.HasMember(key)) return;
    target.AddMember(rapidjson::Value(key, allocator), rapidjson::Value(source[key], allocator), allocator);
}
}

std::string JobInvocation::Serialize(const CommandLineOptions& options, const fs::path& outputRoot,
    const fs::path& configPath)
{
    const bool convert = options.action == CommandAction::Convert;
    const bool catalog = options.action == CommandAction::Catalog;
    rapidjson::StringBuffer buffer;
    JsonWriter writer(buffer);
    writer.StartObject();
    writeString(writer, "operation", convert ? "convert" : catalog ? "catalog" : "repair");
    writer.Key("parameters");
    writer.StartObject();
    writeString(writer, "inputPath", catalog ? options.inputPath : absoluteUtf8(CommonUtils::path_from_utf8(options.inputPath)));
    writeString(writer, "outputDirectory", absoluteUtf8(outputRoot));
    if (!configPath.empty()) writeString(writer, "configPath", absoluteUtf8(configPath));
    if (!options.outputName.empty()) writeString(writer, "outputName", options.outputName);
    if (!options.excludedFolders.empty()) {
        writer.Key("excludedFolders");
        writer.StartArray();
        for (const auto& folder : options.excludedFolders) {
            const auto value = folder.generic_u8string();
            writer.String(reinterpret_cast<const char*>(value.data()),
                static_cast<rapidjson::SizeType>(value.size()));
        }
        writer.EndArray();
    }
    if (convert) writeConversion(writer, options);
    else if (catalog) writeCatalog(writer, options);
    else writeRepair(writer, options);
    writer.EndObject();
    if (catalog && options.catalogBaseGeneration) {
        writer.Key("catalogBaseGeneration");
        writer.Uint64(*options.catalogBaseGeneration);
    }
    if (!catalog && !convert && options.repairCatalogGeneration) {
        writer.Key("repairCatalogGeneration");
        writer.Uint64(*options.repairCatalogGeneration);
    }
    if (!convert && !catalog && !options.repairCatalogDatabasePath.empty()) {
        writeString(writer, "repairCatalogDatabasePath", options.repairCatalogDatabasePath);
        writeString(writer, "repairCatalogRunId", options.repairCatalogRunId);
    }
    writer.EndObject();
    return buffer.GetString();
}

bool JobInvocation::Parse(const std::string& invocation, CommandLineOptions& options, std::string& error)
{
    options = CommandLineOptions{};
    // outputName is a job-only parameter; strip it before the public protocol validation.
    rapidjson::Document document;
    document.Parse(invocation.c_str(), invocation.size());
    std::string outputName;
    std::string request = invocation;
    if (!document.HasParseError() && document.IsObject() && document.HasMember("parameters") &&
        document["parameters"].IsObject() && document["parameters"].HasMember("outputName")) {
        auto& parameters = document["parameters"];
        if (!parameters["outputName"].IsString()) {
            error = "The recorded job has an invalid outputName.";
            return false;
        }
        outputName = parameters["outputName"].GetString();
        parameters.RemoveMember("outputName");
        rapidjson::StringBuffer buffer;
        JsonWriter writer(buffer);
        document.Accept(writer);
        request = buffer.GetString();
    }
    if (!WorkerProtocol::MakeOptions(request, options, error)) return false;
    if (options.action != CommandAction::Convert && options.action != CommandAction::Repair &&
        options.action != CommandAction::Catalog) {
        error = "The recorded job is not a convert, catalog or repair request.";
        return false;
    }
    if (options.action == CommandAction::Catalog) {
        if (!document.IsObject() || !document.HasMember("catalogBaseGeneration") ||
            !document["catalogBaseGeneration"].IsUint64()) {
            error = "This catalog job has no valid base generation. Start a new catalog run.";
            return false;
        }
        options.catalogBaseGeneration = document["catalogBaseGeneration"].GetUint64();
    }
    else if (options.action == CommandAction::Repair && document.HasMember("repairCatalogGeneration")) {
        if (!document["repairCatalogGeneration"].IsUint64() ||
            !document.HasMember("repairCatalogDatabasePath") ||
            !document["repairCatalogDatabasePath"].IsString() ||
            !document.HasMember("repairCatalogRunId") || !document["repairCatalogRunId"].IsString() ||
            document["repairCatalogDatabasePath"].GetStringLength() == 0 ||
            document["repairCatalogRunId"].GetStringLength() == 0 ||
            options.repairCatalogLibraryId.empty() || options.repairCatalogFindingCodes.empty()) {
            error = "This repair job has an incomplete catalog binding. Refresh its finding selection and start a new repair.";
            return false;
        }
        options.repairCatalogGeneration = document["repairCatalogGeneration"].GetUint64();
        options.repairCatalogDatabasePath = document["repairCatalogDatabasePath"].GetString();
        options.repairCatalogRunId = document["repairCatalogRunId"].GetString();
    }
    const auto name = CommonUtils::path_from_utf8(outputName);
    if (!outputName.empty() && (name.has_root_path() || name.has_parent_path() || name == "." || name == "..")) {
        error = "The recorded job has an invalid outputName.";
        return false;
    }
    options.outputName = outputName;
    return true;
}

namespace {
std::string fingerprintJob(const std::string& invocation, const AppSettingsJson& settings, bool legacyCatalog)
{
    rapidjson::Document identity;
    identity.SetObject();
    auto& allocator = identity.GetAllocator();

    rapidjson::Document request;
    request.Parse(invocation.c_str(), invocation.size());
    if (!request.HasParseError() && request.IsObject()) {
        copyMember(identity, request, "operation", allocator);
        copyMember(identity, request, "catalogBaseGeneration", allocator);
        copyMember(identity, request, "repairCatalogGeneration", allocator);
        copyMember(identity, request, "repairCatalogDatabasePath", allocator);
        copyMember(identity, request, "repairCatalogRunId", allocator);
        if (request.HasMember("parameters") && request["parameters"].IsObject()) {
            rapidjson::Value parameters(request["parameters"], allocator);
            parameters.RemoveMember("jobs");
            parameters.RemoveMember("continueOnError");
            parameters.RemoveMember("maxErrors");
            identity.AddMember("parameters", parameters, allocator);
        }
    }

    rapidjson::Document configuration;
    const auto text = settings.toJsonString();
    configuration.Parse(text.c_str(), text.size());
    if (!configuration.HasParseError()) {
        rapidjson::Value shaping(rapidjson::kObjectType);
        // The settings document groups fields into sections (Conversion, Tools, Repair); accept either layout.
        const auto find = [&](const char* key) -> const rapidjson::Value* {
            if (!configuration.IsObject()) return nullptr;
            if (configuration.HasMember(key)) return &configuration[key];
            for (auto group = configuration.MemberBegin(); group != configuration.MemberEnd(); ++group) {
                if (group->value.IsObject() && group->value.HasMember(key)) return &group->value[key];
            }
            return nullptr;
        };
        const std::string_view operation = request.IsObject() && request.HasMember("operation") &&
            request["operation"].IsString() ? request["operation"].GetString() : "";
        const auto keys = operation == "catalog"
            ? std::vector<const char*>{ "ScanTier", "ScanFlacMetadataArchives", "RecursionDirectorySearchDepth" }
            : std::vector<const char*>{ "FFmpeg", "MetadataSidecars", "TagIssueResolution", "Playlists",
                  "SplitCueSheets", "LossySources", "ReplayGain", "Presets", "RepairCategories" };
        for (const auto* key : keys) {
            if (const auto* value = find(key)) {
                shaping.AddMember(rapidjson::Value(key, allocator), rapidjson::Value(*value, allocator), allocator);
            }
        }
        if (operation == "catalog") {
            for (const auto* key : { "Catalog", "MediaDirectoryList", "CatalogExtensions", "FFmpeg", "JsonBatchTargetBytes" }) {
                if (const auto* value = find(key)) {
                    if (!legacyCatalog && std::string_view(key) == "FFmpeg") {
                        rapidjson::Value extraction(rapidjson::kObjectType);
                        copyMember(extraction, *value, "Probe", allocator);
                        copyMember(extraction, *value, "Analysis", allocator);
                        shaping.AddMember(rapidjson::Value(key, allocator), extraction, allocator);
                    }
                    else {
                        shaping.AddMember(rapidjson::Value(key, allocator), rapidjson::Value(*value, allocator), allocator);
                    }
                }
            }
        }
        identity.AddMember("configuration", shaping, allocator);
    }

    rapidjson::StringBuffer buffer;
    JsonWriter writer(buffer);
    identity.Accept(writer);
    return Jobs::Fingerprint(buffer.GetString());
}
}

std::string JobInvocation::Fingerprint(const std::string& invocation, const AppSettingsJson& settings)
{
    return fingerprintJob(invocation, settings, false);
}

bool JobInvocation::MatchesLegacyCatalogFingerprint(const std::string& invocation,
    const AppSettingsJson& settings, const std::string& fingerprint)
{
    return fingerprintJob(invocation, settings, true) == fingerprint;
}
