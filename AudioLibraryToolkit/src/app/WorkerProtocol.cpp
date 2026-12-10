#include "WorkerProtocol.h"

#include <array>
#include <cctype>
#include <condition_variable>
#include <deque>
#include <istream>
#include <mutex>
#include <optional>
#include <ostream>
#include <set>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <unordered_set>

#include <rapidjson/document.h>
#include <rapidjson/error/en.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include "RunLogging.h"
#include "AppSettings.h"
#include "JobJournal.h"
#include "RepairRules.h"
#include "CatalogExtractionSelection.h"

namespace
{
constexpr unsigned kProtocolVersion = 1;
using JsonWriter = rapidjson::Writer<rapidjson::StringBuffer>;

bool hasNonWhitespace(std::string_view value)
{
    for (const unsigned char character : value) {
        if (std::isspace(character) == 0) return true;
    }
    return false;
}

void writeEvent(std::ostream& output, const std::string& requestId, std::string_view type,
    const std::function<void(JsonWriter&)>& fields = {})
{
    rapidjson::StringBuffer buffer;
    JsonWriter writer(buffer);
    writer.StartObject();
    writer.Key("protocolVersion");
    writer.Uint(kProtocolVersion);
    writer.Key("requestId");
    writer.String(requestId.c_str());
    writer.Key("type");
    writer.String(type.data(), static_cast<rapidjson::SizeType>(type.size()));
    if (fields) fields(writer);
    writer.EndObject();
    output.write(buffer.GetString(), static_cast<std::streamsize>(buffer.GetSize()));
    output.put('\n');
    output.flush();
}

bool getString(const rapidjson::Value& object, const char* key, std::string& value,
    bool required, std::string& error)
{
    if (!object.IsObject() || !object.HasMember(key)) {
        if (required) error = std::string("Missing required string: ") + key;
        return !required;
    }
    const auto& member = object[key];
    if (!member.IsString()) {
        error = std::string("Expected a string for: ") + key;
        return false;
    }
    value.assign(member.GetString(), member.GetStringLength());
    if (required && value.empty()) {
        error = std::string("Value must not be empty: ") + key;
        return false;
    }
    return true;
}

bool getBool(const rapidjson::Value& object, const char* key, bool& value, std::string& error)
{
    if (!object.HasMember(key)) return true;
    if (!object[key].IsBool()) {
        error = std::string("Expected a boolean for: ") + key;
        return false;
    }
    value = object[key].GetBool();
    return true;
}

// Error policy limit: 1..100000 failed items, or 0 for no limit; requires continueOnError: true.
bool getMaxErrors(const rapidjson::Value& object, bool continueOnError, std::optional<std::size_t>& value,
    std::string& error)
{
    if (!object.HasMember("maxErrors")) return true;
    if (!object["maxErrors"].IsUint64() || object["maxErrors"].GetUint64() > 100000) {
        error = "maxErrors must be an integer from 0 (no limit) to 100000.";
        return false;
    }
    if (!continueOnError) {
        error = "maxErrors requires continueOnError: true.";
        return false;
    }
    value = static_cast<std::size_t>(object["maxErrors"].GetUint64());
    return true;
}

bool parseTagIssueResolutions(const rapidjson::Value& params, ConversionOptions& conversion,
    std::string& error)
{
    if (!params.HasMember("tagIssueResolutions")) return true;
    const auto& value = params["tagIssueResolutions"];
    if (!value.IsObject()) {
        error = "Expected an object for tagIssueResolutions.";
        return false;
    }

    for (auto member = value.MemberBegin(); member != value.MemberEnd(); ++member) {
        const std::string_view key(member->name.GetString(), member->name.GetStringLength());
        bool known = false;
        for (const auto kind : Mp3TagIssues::AllKinds) {
            if (key == Mp3TagIssues::Key(kind)) {
                known = true;
                break;
            }
        }
        if (!known) {
            error = "Unknown tag issue resolution: " + std::string(key);
            return false;
        }
    }

    for (const auto kind : Mp3TagIssues::AllKinds) {
        const auto* key = Mp3TagIssues::Key(kind);
        if (!value.HasMember(key)) continue;
        const auto& actionValue = value[key];
        if (!actionValue.IsString()) {
            error = std::string("Expected a string for tag issue resolution: ") + key;
            return false;
        }
        const std::string_view actionName(actionValue.GetString(), actionValue.GetStringLength());
        Mp3TagIssues::Action action = Mp3TagIssues::Action::Unresolved;
        if (actionName == "apply") action = Mp3TagIssues::Action::Apply;
        else if (actionName == "alternative") action = Mp3TagIssues::Action::Alternative;
        else if (actionName == "skipFiles") action = Mp3TagIssues::Action::SkipFiles;
        else if (actionName == "stop") action = Mp3TagIssues::Action::Stop;
        else {
            error = std::string("Invalid tag issue resolution for ") + key + ".";
            return false;
        }

        bool allowed = false;
        for (const auto& choice : Mp3TagIssues::Choices(kind)) {
            if (choice.action == action) {
                allowed = true;
                break;
            }
        }
        if (!allowed) {
            error = std::string("Unsupported tag issue resolution for ") + key + ".";
            return false;
        }
        conversion.tagIssues.Set(kind, action);
    }
    return true;
}

std::string databaseCommandFor(const std::string& operation)
{
    static const std::map<std::string, std::string> commands{
        {"databaseInfo", "info"}, {"checkDatabase", "check"}, {"backupDatabase", "backup"},
        {"catalogStatistics", "statistics"}, {"missingFiles", "missingFiles"}, {"catalogFailures", "catalogFailures"},
        {"optimizeDatabase", "optimize"}, {"relocateCatalog", "relocate"}, {"pruneCatalog", "prune"},
        {"restoreDatabase", "restore"} };
    const auto found = commands.find(operation);
    return found == commands.end() ? std::string{} : found->second;
}

bool readExcludedFolders(const rapidjson::Value& value, SourceFolderScope::Folders& folders, std::string& error)
{
    if (value.IsArray()) {
        for (const auto& item : value.GetArray()) {
            if (!item.IsString() ||
                !SourceFolderScope::IsRelativeFolder({item.GetString(), item.GetStringLength()})) {
                error = "Folder exclusions must be non-empty root-relative paths with '/' separators.";
                return false;
            }
            folders.push_back(CommonUtils::path_from_utf8({item.GetString(), item.GetStringLength()}));
        }
        return true;
    }
    error = "Folder exclusions must be an array.";
    return false;
}

bool makeOptions(const rapidjson::Value& request, CommandLineOptions& options,
    std::string& error)
{
    std::string operation;
    if (!getString(request, "operation", operation, true, error)) return false;
    if (!request.HasMember("parameters") || !request["parameters"].IsObject()) {
        error = "Expected an object for parameters.";
        return false;
    }
    const auto& params = request["parameters"];
    if (params.HasMember("repairPaths") && operation != "repair") {
        error = "repairPaths is supported only for repair.";
        return false;
    }
    std::string inputKey;
    if (operation == "convert") {
        options.action = CommandAction::Convert;
        inputKey = "inputPath";
    }
    else if (operation == "readConfiguration") {
        options.action = CommandAction::ReadConfiguration;
    }
    else if (operation == "checkConfigurationUpgrade") {
        options.action = CommandAction::CheckConfigurationUpgrade;
    }
    else if (operation == "migrateConfiguration") {
        options.action = CommandAction::MigrateConfiguration;
        if (!getString(params, "configRevision", options.configRevision, true, error)) return false;
    }
    else if (operation == "validateConfiguration") {
        options.action = CommandAction::ValidateConfiguration;
    }
    else if (operation == "saveConfiguration") {
        options.action = CommandAction::SaveConfiguration;
    }
    else if (operation == "initializeDefaultConfig") {
        options.action = CommandAction::InitializeDefaultConfig;
    }
    else if (operation == "repair") {
        options.action = CommandAction::Repair;
        inputKey = "inputPath";
    }
    else if (operation == "initializeConfig") {
        options.action = CommandAction::InitializeConfig;
        inputKey = "libraryPath";
    }
    else if (operation == "catalog") {
        options.action = CommandAction::Catalog;
        inputKey = "inputPath";
    }
    else if (operation == "duplicates") {
        options.action = CommandAction::Duplicates;
        if (!params.HasMember("libraryIds") || !params["libraryIds"].IsArray() ||
            params["libraryIds"].Empty()) {
            error = "libraryIds must be a non-empty array.";
            return false;
        }
        for (const auto& id : params["libraryIds"].GetArray()) {
            if (!id.IsString() || id.GetStringLength() == 0) {
                error = "libraryIds must contain only non-empty strings.";
                return false;
            }
            options.duplicateLibraryIds.emplace_back(id.GetString(), id.GetStringLength());
        }
    }
    else if (operation == "trackDuplicates") {
        options.action = CommandAction::TrackDuplicates;
        if (!params.HasMember("libraryIds") || !params["libraryIds"].IsArray() ||
            params["libraryIds"].Empty()) {
            error = "libraryIds must be a non-empty array.";
            return false;
        }
        for (const auto& id : params["libraryIds"].GetArray()) {
            if (!id.IsString() || id.GetStringLength() == 0) {
                error = "libraryIds must contain only non-empty strings.";
                return false;
            }
            options.trackDuplicateLibraryIds.emplace_back(id.GetString(), id.GetStringLength());
        }
        if (!getString(params, "reportPath", options.reportPath, true, error)) return false;
    }
    else if (operation == "listCatalogs") {
        options.action = CommandAction::ListCatalogs;
        if (params.HasMember("shared")) {
            error = "listCatalogs always reads SQLite; omit the shared parameter.";
            return false;
        }
    }
    else if (operation == "listSourceFolders") {
        options.action = CommandAction::ListSourceFolders;
        if (!getString(params, "parent", options.sourceFoldersParent, false, error) ||
            !getString(params, "inputPath", options.inputPath, false, error) ||
            !getString(params, "libraryId", options.sourceFoldersLibraryId, false, error)) return false;
        if (options.inputPath.empty() == options.sourceFoldersLibraryId.empty() ||
            (!options.sourceFoldersParent.empty() &&
                !SourceFolderScope::IsRelativeFolder(options.sourceFoldersParent))) {
            error = "listSourceFolders requires either inputPath or libraryId and an optional relative parent.";
            return false;
        }
    }
    else if (operation == "forgetCatalog" || operation == "deleteCatalog") {
        options.action = operation == "forgetCatalog"
            ? CommandAction::ForgetCatalog : CommandAction::DeleteCatalog;
        if (!getString(params, "libraryId", options.catalogMaintenanceLibraryId, true, error) ||
            !getString(params, "generation", options.catalogMaintenanceGeneration, true, error)) return false;
        if (operation == "deleteCatalog" &&
            !getString(params, "backupPath", options.catalogBackupPath, true, error)) return false;
    }
    else if (const auto databaseCommand = databaseCommandFor(operation); !databaseCommand.empty()) {
        options.action = CommandAction::Database;
        options.databaseCommand = databaseCommand;
        if (databaseCommand == "relocate" || databaseCommand == "prune") {
            if (!getString(params, "libraryId", options.catalogMaintenanceLibraryId, true, error) ||
                !getString(params, "generation", options.catalogMaintenanceGeneration, true, error)) return false;
        }
        if (databaseCommand == "relocate" &&
            !getString(params, "newRoot", options.databaseNewRoot, true, error)) return false;
        if ((databaseCommand == "backup" || databaseCommand == "restore") &&
            !getString(params, "backupPath", options.catalogBackupPath, true, error)) return false;
        if (databaseCommand == "prune" &&
            !getString(params, "backupPath", options.catalogBackupPath, false, error)) return false;
        if (databaseCommand == "restore" &&
            !getString(params, "restorePath", options.databaseRestorePath, true, error)) return false;
        if ((databaseCommand == "statistics" || databaseCommand == "missingFiles" ||
             databaseCommand == "catalogFailures") &&
            params.HasMember("libraryIds")) {
            if (!params["libraryIds"].IsArray()) {
                error = "libraryIds must be an array.";
                return false;
            }
            for (const auto& id : params["libraryIds"].GetArray()) {
                if (!id.IsString() || id.GetStringLength() == 0) {
                    error = "libraryIds must contain only non-empty strings.";
                    return false;
                }
                options.databaseLibraryIds.emplace_back(id.GetString(), id.GetStringLength());
            }
        }
    }
    else if (operation == "exportCatalogCsv") {
        options.action = CommandAction::ExportCatalogCsv;
        if (!params.HasMember("libraryIds") || !params["libraryIds"].IsArray() ||
            params["libraryIds"].Empty()) {
            error = "libraryIds must be a non-empty array.";
            return false;
        }
        for (const auto& id : params["libraryIds"].GetArray()) {
            if (!id.IsString() || id.GetStringLength() == 0) {
                error = "libraryIds must contain only non-empty strings.";
                return false;
            }
            options.exportLibraryIds.emplace_back(id.GetString(), id.GetStringLength());
        }
        if (params.HasMember("format")) {
            if (!params["format"].IsString()) {
                error = "format must be csv or json.";
                return false;
            }
            options.catalogExportFormat.assign(params["format"].GetString(),
                params["format"].GetStringLength());
            if (options.catalogExportFormat != "csv" && options.catalogExportFormat != "json") {
                error = "format must be csv or json.";
                return false;
            }
        }
        if (params.HasMember("fields")) {
            if (!params["fields"].IsArray()) {
                error = "fields must be an array of catalog export field names.";
                return false;
            }
            static const std::set<std::string> validFields{
                "technical", "normalizedTags", "rawTags", "structure", "findings", "verification"
            };
            options.catalogExportFields.clear();
            for (const auto& field : params["fields"].GetArray()) {
                if (!field.IsString() || field.GetStringLength() == 0) {
                    error = "fields must contain only non-empty strings.";
                    return false;
                }
                std::string value(field.GetString(), field.GetStringLength());
                if (!validFields.contains(value)) {
                    error = "Unknown catalog export field '" + value + "'.";
                    return false;
                }
                if (!options.catalogExportFields.insert(std::move(value)).second) {
                    error = "fields must not contain duplicate catalog export field names.";
                    return false;
                }
            }
        }
        if (params.HasMember("audioFormat")) {
            if (!params["audioFormat"].IsString() ||
                !hasNonWhitespace(std::string_view(params["audioFormat"].GetString(),
                    params["audioFormat"].GetStringLength()))) {
                error = "audioFormat must be a non-empty string.";
                return false;
            }
            options.catalogExportAudioFormat.assign(params["audioFormat"].GetString(),
                params["audioFormat"].GetStringLength());
        }
        if (params.HasMember("findingCodes")) {
            if (!params["findingCodes"].IsArray()) {
                error = "findingCodes must be an array of exact finding codes.";
                return false;
            }
            std::set<std::string> uniqueCodes;
            for (const auto& code : params["findingCodes"].GetArray()) {
                if (!code.IsString() ||
                    !hasNonWhitespace(std::string_view(code.GetString(), code.GetStringLength()))) {
                    error = "findingCodes must contain only non-empty strings.";
                    return false;
                }
                std::string value(code.GetString(), code.GetStringLength());
                if (!uniqueCodes.insert(value).second) {
                    error = "findingCodes must not contain duplicates.";
                    return false;
                }
                options.catalogExportFindingCodes.push_back(std::move(value));
            }
        }
    }
    else if (operation == "listUnfinishedWork") {
        options.action = CommandAction::Jobs;
        options.jobsCommand = "list";
        options.jobsJson = true;
        if (!getBool(params, "includeStale", options.jobsAll, error)) return false;
        return true;
    }
    else if (operation == "resume" || operation == "dismissUnfinishedWork" || operation == "retryFailedItems") {
        if (!getString(params, "jobId", options.jobId, true, error)) return false;
        if (operation == "resume") {
            options.action = CommandAction::Resume;
            if (!getBool(params, "skipSuspect", options.skipSuspect, error) ||
                !getBool(params, "acceptChanges", options.acceptJobChanges, error) ||
                !getBool(params, "allowMassRemoval", options.allowMassRemoval, error)) return false;
            if (params.HasMember("continueOnError")) {
                bool continueOnError = false;
                if (!getBool(params, "continueOnError", continueOnError, error)) return false;
                options.resumeContinueOnError = continueOnError;
            }
            if (!getMaxErrors(params, options.resumeContinueOnError.value_or(false),
                    options.resumeMaxErrors, error)) return false;
        }
        else {
            options.action = CommandAction::Jobs;
            options.jobsCommand = operation == "dismissUnfinishedWork" ? "dismiss" : "retry";
        }
        return true;
    }
    else {
        error = "Unsupported operation: " + operation;
        return false;
    }

    if (!inputKey.empty() && !getString(params, inputKey.c_str(), options.inputPath, true, error))
        return false;
    if (params.HasMember("excludedFolders")) {
        if (operation != "convert" && operation != "catalog" && operation != "repair") {
            error = "excludedFolders is not supported for this operation.";
            return false;
        }
        if (!readExcludedFolders(params["excludedFolders"], options.excludedFolders, error)) return false;
        options.conversion.excludedFolders = options.excludedFolders;
    }
    if (params.HasMember("catalogExcludedFolders")) {
        const auto* ids = operation == "duplicates" ? &options.duplicateLibraryIds :
            operation == "trackDuplicates" ? &options.trackDuplicateLibraryIds :
            operation == "exportCatalogCsv" ? &options.exportLibraryIds : nullptr;
        const auto& scopes = params["catalogExcludedFolders"];
        if (!ids || !scopes.IsObject()) {
            error = "catalogExcludedFolders requires a saved-catalog operation and an object keyed by library ID.";
            return false;
        }
        for (auto member = scopes.MemberBegin(); member != scopes.MemberEnd(); ++member) {
            const std::string id(member->name.GetString(), member->name.GetStringLength());
            if (std::ranges::find(*ids, id) == ids->end()) {
                error = "Folder exclusions refer to a library outside the selection.";
                return false;
            }
            SourceFolderScope::Folders folders;
            if (!readExcludedFolders(member->value, folders, error)) return false;
            if (!folders.empty() && !options.catalogExcludedFolders.emplace(id, std::move(folders)).second) {
                error = "Folder exclusions contain a repeated library ID.";
                return false;
            }
        }
    }
    if (params.HasMember("outputDirectory")) {
        if (!getString(params, "outputDirectory", options.outputDirectory, true, error)) return false;
        options.outputDirectorySpecified = true;
    }
    if (params.HasMember("configPath")) {
        if (!getString(params, "configPath", options.configPath, true, error)) return false;
        options.configPathSpecified = true;
    }
    if (options.action == CommandAction::ValidateConfiguration ||
        options.action == CommandAction::SaveConfiguration) {
        if (!getString(params, "configRevision", options.configRevision, true, error) ||
            !getString(params, "configurationPatch", options.configurationPatch, true, error)) return false;
    }

    if (operation == "convert") {
        std::string target;
        if (params.HasMember("target")) {
            if (!getString(params, "target", target, true, error)) return false;
            if (!ParseAudioTarget(target, options.conversion.target)) {
                error = "target must be 'flac', 'mp3', 'opus' or 'aac'.";
                return false;
            }
        }
        options.conversion.targetSpecified = params.HasMember("target");
        if (params.HasMember("preset")) {
            if (!getString(params, "preset", options.conversion.preset, true, error)) return false;
            if (options.conversion.preset.empty()) {
                error = "preset must be a non-empty configured preset name.";
                return false;
            }
        }
        if (params.HasMember("bitrate")) {
            if (!params["bitrate"].IsInt() || params["bitrate"].GetInt() < 6 ||
                params["bitrate"].GetInt() > 512) {
                error = "bitrate must be an integer from 6 to 512 kbps.";
                return false;
            }
            options.conversion.bitrate = params["bitrate"].GetInt();
        }
        if (params.HasMember("mp3Quality")) {
            if (!params["mp3Quality"].IsInt() || params["mp3Quality"].GetInt() < 0 ||
                params["mp3Quality"].GetInt() > 9) {
                error = "mp3Quality must be an integer from 0 to 9.";
                return false;
            }
            options.conversion.mp3Quality = params["mp3Quality"].GetInt();
        }
        if (!getBool(params, "downmixToStereo", options.conversion.downmixToStereo, error) ||
            !getBool(params, "overwrite", options.overwrite, error) ||
            !getBool(params, "update", options.conversion.updateExisting, error) ||
            !getBool(params, "noMetadataSidecar", options.noMetadataSidecar, error) ||
            !parseTagIssueResolutions(params, options.conversion, error)) return false;
        if (params.HasMember("metadataSidecar")) {
            std::string format;
            MetadataSidecarFormat parsed{};
            if (!getString(params, "metadataSidecar", format, true, error) ||
                !ParseMetadataSidecarFormat(format, parsed)) {
                if (error.empty()) error = "metadataSidecar must be 'none', 'binary', 'json' or 'both'.";
                return false;
            }
            if (options.noMetadataSidecar && parsed != MetadataSidecarFormat::None) {
                error = "noMetadataSidecar cannot be combined with metadataSidecar '" + format + "'.";
                return false;
            }
            options.metadataSidecar = parsed;
        }
        if (params.HasMember("unverifiedOutputPolicy")) {
            std::string policyName;
            if (!getString(params, "unverifiedOutputPolicy", policyName, true, error) ||
                !ParseUpdateUnverifiedOutputPolicy(
                    policyName, options.conversion.updateUnverifiedOutputPolicy)) {
                if (error.empty()) error = "unverifiedOutputPolicy must be 'rebuild' or 'keep'.";
                return false;
            }
        }
        if (options.conversion.updateUnverifiedOutputPolicy != UpdateUnverifiedOutputPolicy::Unspecified &&
            !options.conversion.updateExisting) {
            error = "unverifiedOutputPolicy requires update: true.";
            return false;
        }
        if (options.overwrite && options.conversion.updateExisting) {
            error = "overwrite and update cannot be combined.";
            return false;
        }
        if (params.HasMember("continueOnError")) {
            bool continueOnError = false;
            if (!getBool(params, "continueOnError", continueOnError, error)) return false;
            options.conversion.continueOnError = continueOnError;
        }
        if (!getMaxErrors(params, options.conversion.continueOnError.value_or(false),
                options.conversion.maxErrors, error)) return false;
        if (params.HasMember("playlists")) {
            bool playlists = false;
            if (!getBool(params, "playlists", playlists, error)) return false;
            options.conversion.playlists = playlists;
        }
        if (params.HasMember("splitCueSheets")) {
            bool splitCueSheets = false;
            if (!getBool(params, "splitCueSheets", splitCueSheets, error)) return false;
            options.conversion.splitCueSheets = splitCueSheets;
        }
        if (params.HasMember("lossySources")) {
            std::string policyName;
            LossySourcePolicy policy{};
            if (!getString(params, "lossySources", policyName, true, error)) return false;
            if (!ParseLossySourcePolicy(policyName, policy)) {
                error = "lossySources must be 'skip', 'copy' or 'transcode'.";
                return false;
            }
            options.conversion.lossySources = policy;
        }
        if (params.HasMember("replayGain")) {
            std::string modeName;
            ReplayGainMode mode{};
            if (!getString(params, "replayGain", modeName, true, error)) return false;
            if (!ParseReplayGainMode(modeName, mode)) {
                error = "replayGain must be 'off', 'track' or 'album'.";
                return false;
            }
            options.conversion.replayGain = mode;
        }
        if (params.HasMember("maxArtworkSize")) {
            const auto& value = params["maxArtworkSize"];
            if (!value.IsInt() || value.GetInt() < 0 || value.GetInt() > 8192 ||
                (value.GetInt() > 0 && value.GetInt() < 64)) {
                error = "maxArtworkSize must be 0 (keep original artwork) or an integer from 64 to 8192.";
                return false;
            }
            options.conversion.maxArtworkSize = value.GetInt();
        }
        if (params.HasMember("flac")) {
            if (!params["flac"].IsObject()) {
                error = "flac must be an object of Tools.FFmpeg.Flac settings.";
                return false;
            }
            if (options.conversion.targetSpecified && options.conversion.target != AudioTarget::Flac) {
                error = "flac settings require target 'flac'.";
                return false;
            }
            rapidjson::StringBuffer overrides;
            JsonWriter overridesWriter(overrides);
            params["flac"].Accept(overridesWriter);
            FlacFormatSettings checked;
            if (!AppSettingsJson::ApplyFlacOverrides(overrides.GetString(), checked, error)) return false;
            options.conversion.flacOverrides = overrides.GetString();
        }
        if (params.HasMember("jobs")) {
            if (!params["jobs"].IsInt() || params["jobs"].GetInt() < 0 ||
                params["jobs"].GetInt() > 16) {
                error = "jobs must be an integer from 0 (automatic) to 16.";
                return false;
            }
            options.conversion.jobs = params["jobs"].GetInt();
        }
    }
    else if (operation == "initializeConfig") {
        if (!params.HasMember("outputDirectory") || options.outputDirectory.empty()) {
            error = "initializeConfig requires a non-empty outputDirectory.";
            return false;
        }
    }
    else if (operation == "repair") {
        if (!getBool(params, "overwrite", options.overwrite, error) ||
            !getBool(params, "dryRun", options.repairDryRun, error) ||
            !getBool(params, "removeId3v1", options.repairRemoveId3v1, error) ||
            !getBool(params, "recoverFlac", options.recoverFlac, error) ||
            !options.repairCategories.Read(params, "repairCategories", error)) return false;
        if (params.HasMember("repairPaths")) {
            if (!params["repairPaths"].IsArray() || params["repairPaths"].Empty() ||
                params["repairPaths"].Size() > 10000) {
                error = "repairPaths must contain 1 to 10000 source-relative file or album paths.";
                return false;
            }
            if (!readExcludedFolders(params["repairPaths"], options.repairPaths, error)) return false;
        }
        if (!getString(params, "catalogLibraryId", options.repairCatalogLibraryId, false, error)) return false;
        if (params.HasMember("catalogFindingCodes")) {
            if (!params["catalogFindingCodes"].IsArray() || params["catalogFindingCodes"].Empty()) {
                error = "catalogFindingCodes must be a non-empty array of finding codes.";
                return false;
            }
            for (const auto& code : params["catalogFindingCodes"].GetArray()) {
                if (!code.IsString() || code.GetStringLength() == 0) {
                    error = "catalogFindingCodes must contain only non-empty strings.";
                    return false;
                }
                options.repairCatalogFindingCodes.emplace_back(code.GetString(), code.GetStringLength());
            }
        }
        if (options.repairCatalogLibraryId.empty() != options.repairCatalogFindingCodes.empty()) {
            error = "catalogLibraryId and catalogFindingCodes must be supplied together.";
            return false;
        }
        if (!options.repairPaths.empty() && !options.repairCatalogLibraryId.empty()) {
            error = "repairPaths cannot be combined with a catalog finding filter.";
            return false;
        }
        if (params.HasMember("jobs")) {
            if (!params["jobs"].IsInt() || params["jobs"].GetInt() < 1 ||
                params["jobs"].GetInt() > 16) {
                error = "jobs must be an integer from 1 to 16.";
                return false;
            }
            options.repairJobs = static_cast<std::size_t>(params["jobs"].GetInt());
        }
        if (params.HasMember("rules")) {
            if (!params["rules"].IsArray()) {
                error = "rules must be an array of rule ids.";
                return false;
            }
            for (const auto& rule : params["rules"].GetArray()) {
                if (!rule.IsString() || rule.GetStringLength() == 0) {
                    error = "rules must contain only non-empty strings.";
                    return false;
                }
                const std::string id(rule.GetString(), rule.GetStringLength());
                if (!RepairRules::IsKnownRule(id)) {
                    error = "Unknown repair rule: " + id;
                    return false;
                }
                options.repairRules.insert(id);
            }
        }
    }
    else if (operation == "catalog") {
        if (!getBool(params, "fullRescan", options.fullRescan, error)) return false;
        if (!getBool(params, "exportJson", options.exportCatalogJson, error) ||
            !getBool(params, "allowMassRemoval", options.allowMassRemoval, error) ||
            !getBool(params, "continueOnError", options.catalogContinueOnError, error) ||
            !getMaxErrors(params, options.catalogContinueOnError, options.maxErrors, error)) return false;
        if (params.HasMember("replaceCatalogs")) {
            const auto& replacements = params["replaceCatalogs"];
            if (!replacements.IsArray() || replacements.Empty()) {
                error = "replaceCatalogs must be a non-empty array of approved saved catalog generations.";
                return false;
            }
            std::set<std::string> seen;
            for (const auto& replacement : replacements.GetArray()) {
                if (!replacement.IsObject() || !replacement.HasMember("libraryId") ||
                    !replacement["libraryId"].IsString() ||
                    replacement["libraryId"].GetStringLength() == 0 ||
                    !replacement.HasMember("generation") ||
                    !replacement["generation"].IsUint64()) {
                    error = "Each replaceCatalogs entry requires a non-empty libraryId and integer generation.";
                    return false;
                }
                CatalogReplacementApproval approval{
                    std::string(replacement["libraryId"].GetString(),
                        replacement["libraryId"].GetStringLength()),
                    replacement["generation"].GetUint64()
                };
                if (!seen.insert(approval.libraryUid).second) {
                    error = "replaceCatalogs cannot contain duplicate libraryId values.";
                    return false;
                }
                options.replacementCatalogs.push_back(std::move(approval));
            }
            if (!getString(params, "backupPath", options.catalogReplacementBackupPath, true, error)) return false;
        } else if (params.HasMember("backupPath")) {
            error = "backupPath is supported only with replaceCatalogs.";
            return false;
        }
        if (params.HasMember("profile")) {
            std::string profile;
            if (!getString(params, "profile", profile, true, error)) return false;
            if (profile != "standard" && profile != "verify" && profile != "analyze") {
                error = "profile must be 'standard', 'verify', or 'analyze'.";
                return false;
            }
            options.scanTier = profile == "verify" ? "integrity" :
                profile == "analyze" ? "analysis" : "catalog";
            options.scanTierSpecified = true;
        }
        if (params.HasMember("archiveFlacMetadata")) {
            const auto& archive = params["archiveFlacMetadata"];
            if (archive.IsBool()) {
                options.flacMetadataArchive = archive.GetBool() ? MetadataSidecarFormat::Binary : MetadataSidecarFormat::None;
            } else if (!archive.IsString() || !ParseMetadataSidecarFormat(archive.GetString(), options.flacMetadataArchive)) {
                error = "archiveFlacMetadata must be a boolean or one of 'none', 'binary', 'json', 'both'.";
                return false;
            }
            options.flacMetadataArchiveSpecified = true;
        }
        if (params.HasMember("groupOverrides")) {
            const auto& overrides = params["groupOverrides"];
            if (!overrides.IsObject()) {
                error = "groupOverrides must be an object of optional extraction-group booleans.";
                return false;
            }
            for (auto member = overrides.MemberBegin(); member != overrides.MemberEnd(); ++member) {
                const std::string group(member->name.GetString(), member->name.GetStringLength());
                if (!member->value.IsBool()) {
                    error = "groupOverrides values must be booleans.";
                    return false;
                }
                options.catalogGroupOverrides.emplace(group, member->value.GetBool());
            }
        }
        CatalogExtractionSelection selection;
        if (!CatalogExtractionSelection::FromProfile(options.scanTier,
                options.catalogGroupOverrides, selection, error)) return false;
    }
    else if (operation == "duplicates") {
        if (!getBool(params, "openFolders", options.openDuplicateFolders, error) ||
            !getString(params, "reportPath", options.reportPath, false, error)) return false;
        if (params.HasMember("duplicateQuarantinePaths")) {
            if (!params["duplicateQuarantinePaths"].IsArray()) {
                error = "duplicateQuarantinePaths must be an array of album paths.";
                return false;
            }
            for (const auto& albumPath : params["duplicateQuarantinePaths"].GetArray()) {
                if (!albumPath.IsString() || albumPath.GetStringLength() == 0) {
                    error = "duplicateQuarantinePaths must contain only non-empty strings.";
                    return false;
                }
                options.duplicateQuarantinePaths.emplace_back(
                    albumPath.GetString(), albumPath.GetStringLength());
            }
        }
        if (params.HasMember("duplicateSelectionAction")) {
            error = "duplicateSelectionAction is no longer supported; duplicate selections are copy-only.";
            return false;
        }
        if (!options.duplicateQuarantinePaths.empty() && !options.catalogExcludedFolders.empty()) {
            error = "Whole-album copy is not available for a folder-scoped duplicate search.";
            return false;
        }
    }
    return true;
}

std::string parseErrorText(const rapidjson::Document& document)
{
    return std::string("Invalid JSON request: ") + rapidjson::GetParseError_En(document.GetParseError());
}

void writeError(std::ostream& output, std::string requestId, std::string message)
{
    writeEvent(output, requestId, "error", [&message](JsonWriter& writer) {
        writer.Key("message");
        writer.String(message.c_str());
    });
}
}

bool WorkerProtocol::MakeOptions(const std::string& requestJson, CommandLineOptions& options, std::string& error)
{
    rapidjson::Document request;
    request.Parse(requestJson.c_str(), requestJson.size());
    if (request.HasParseError() || !request.IsObject()) {
        error = request.HasParseError() ? parseErrorText(request) : "Request must be a JSON object.";
        return false;
    }
    return makeOptions(request, options, error);
}

int WorkerProtocol::Run(std::istream& input, std::ostream& output, const OperationRunner& runOperation)
{
    // The operation redirects cout while this thread reads stdin. A tied input would flush that
    // changing stream buffer concurrently, even though protocol output itself is synchronized.
    struct RestoreTie {
        std::istream& input;
        std::ostream* previous;
        ~RestoreTie() { input.tie(previous); }
    } restoreTie{ input, input.tie(nullptr) };
    std::mutex outputMutex;
    const auto emit = [&](const std::string& id, std::string_view type,
                          const std::function<void(JsonWriter&)>& fields = {}) {
        std::lock_guard lock(outputMutex);
        writeEvent(output, id, type, fields);
    };
    const auto emitError = [&](const std::string& id, std::string message) {
        std::lock_guard lock(outputMutex);
        writeError(output, id, std::move(message));
    };
    emit("", "ready", [](JsonWriter& writer) {
        writer.Key("capabilities");
        writer.StartArray();
        for (const auto* capability : std::array{
                "convert", "catalog", "duplicates", "trackDuplicates", "listCatalogs", "forgetCatalog",
                "deleteCatalog", "exportCatalogCsv", "listSourceFolders", "databaseInfo", "checkDatabase", "backupDatabase",
                "catalogStatistics", "missingFiles", "catalogFailures", "optimizeDatabase", "relocateCatalog", "pruneCatalog",
                "restoreDatabase", "repair", "initializeConfig",
                "initializeDefaultConfig", "readConfiguration", "validateConfiguration",
                "saveConfiguration", "checkConfigurationUpgrade", "migrateConfiguration",
                "listUnfinishedWork", "resume", "dismissUnfinishedWork", "retryFailedItems" }) {
            writer.String(capability);
        }
        writer.EndArray();
        writer.Key("features");
        writer.StartArray();
        writer.String("repair.categories.v1");
        writer.String("repair.flac-recovery.v1");
        writer.String("progress.structured.v1");
        writer.String("duplicates.libraryIds.v1");
        writer.String("catalogs.inventory.v1");
        writer.String("catalogs.maintenance.v1");
        writer.String("catalog.csv-export.v1");
        writer.String("catalog.export-options.v1");
        writer.String("database.maintenance.v1");
        writer.String("duplicates.tracks.v1");
        writer.String("repair.catalog-findings.v1");
        writer.String("catalog.group-overrides.v1");
        writer.String("source.folder-scope.v1");
        writer.String("convert.flac-settings.v1");
        writer.String("jobs.resume.v1");
        writer.String("jobs.resume-mass-removal.v1");
        writer.String("jobs.resume-error-policy.v1");
        writer.String("repair.paths.v1");
        writer.String("catalog.rescan-summary.v1");
        writer.String("catalog.replace.v1");
        writer.String("catalog.replace-scoped.v1");
        writer.String("operation.pause.v1");
        writer.String("operation.error-policy.v1");
        writer.EndArray();
    });

    // Requests run one at a time; the reader thread keeps accepting control lines (pause) meanwhile.
    std::mutex queueMutex;
    std::condition_variable queueReady;
    std::deque<std::optional<std::string>> queue;
    std::string activeRequestId;
    bool activePausable = false;
    // A pause that races with its request's completion is moot, not an error.
    std::unordered_set<std::string> finishedRequests;
    std::thread reader([&] {
        std::string text;
        while (std::getline(input, text)) {
            rapidjson::Document control;
            control.Parse(text.c_str(), text.size());
            if (!control.HasParseError() && control.IsObject() && control.HasMember("type") &&
                control["type"].IsString() && std::string_view(control["type"].GetString()) == "control") {
                std::string requestId, action, scopeName = "album", error;
                if (!getString(control, "requestId", requestId, true, error) ||
                    !getString(control, "action", action, true, error) ||
                    !getString(control, "scope", scopeName, false, error)) {
                    emitError(requestId, error);
                    continue;
                }
                const auto scope = Jobs::ParsePauseScope(scopeName);
                if (action != "pause" || !scope || (*scope != Jobs::PauseScope::Album &&
                        *scope != Jobs::PauseScope::Item)) {
                    emitError(requestId, "Control must be action 'pause' with scope 'album' or 'item'.");
                    continue;
                }
                bool accepted = false;
                std::string refusal;
                {
                    std::lock_guard lock(queueMutex);
                    if (activeRequestId != requestId && finishedRequests.contains(requestId)) continue;
                    if (activeRequestId != requestId) refusal = "No running request '" + requestId + "' to pause.";
                    else if (!activePausable) refusal = "Only convert, repair, scan and resume runs can be paused.";
                    else {
                        // Apply under the same lock as completion, before another request can reset it.
                        Jobs::PauseController::Request(*scope, "user");
                        accepted = true;
                    }
                }
                if (!accepted) {
                    emitError(requestId, refusal);
                    continue;
                }
                emit(requestId, "pauseRequested", [&](JsonWriter& writer) {
                    writer.Key("scope");
                    writer.String(Jobs::PauseScopeKey(*scope));
                });
                continue;
            }
            std::lock_guard lock(queueMutex);
            queue.emplace_back(std::move(text));
            queueReady.notify_one();
        }
        std::lock_guard lock(queueMutex);
        queue.emplace_back(std::nullopt);
        queueReady.notify_one();
    });

    while (true) {
        std::string line;
        {
            std::unique_lock lock(queueMutex);
            queueReady.wait(lock, [&] { return !queue.empty(); });
            auto next = std::move(queue.front());
            queue.pop_front();
            if (!next) break;
            line = std::move(*next);
        }
        rapidjson::Document request;
        request.Parse(line.c_str(), line.size());
        std::string requestId;
        if (request.HasParseError()) {
            emitError("", parseErrorText(request));
            continue;
        }
        std::string requestIdError;
        if (!request.IsObject() ||
            !getString(request, "requestId", requestId, true, requestIdError)) {
            emitError("", "Request must be an object with a non-empty requestId.");
            continue;
        }
        if (!request.HasMember("protocolVersion") || !request["protocolVersion"].IsUint() ||
            request["protocolVersion"].GetUint() != kProtocolVersion) {
            emitError(requestId, "Unsupported or missing protocolVersion.");
            continue;
        }
        std::string type;
        std::string error;
        if (!getString(request, "type", type, true, error) ||
            (type != "run" && type != "preview")) {
            emitError(requestId, error.empty() ? "type must be 'run' or 'preview'." : std::move(error));
            continue;
        }

        CommandLineOptions options;
        if (!makeOptions(request, options, error)) {
            emitError(requestId, std::move(error));
            continue;
        }
        options.preview = type == "preview";
        if (options.preview && options.action != CommandAction::Convert &&
            options.action != CommandAction::Repair &&
            options.action != CommandAction::ExportCatalogCsv &&
            !(options.action == CommandAction::Database && options.databaseCommand == "prune")) {
            emitError(requestId,
                "Preview is supported only for convert, repair, catalog export and prune operations.");
            continue;
        }
        if (!options.preview && options.action == CommandAction::Database &&
            options.databaseCommand == "prune" && options.catalogBackupPath.empty()) {
            emitError(requestId, "backupPath is required to prune saved history.");
            continue;
        }

        Jobs::PauseController::Reset();
        std::string jobId;
        Jobs::SetJobStartedHandler([&](const Jobs::JobRecord& record, bool resumed) {
            {
                std::lock_guard lock(queueMutex);
                jobId = record.id;
            }
            emit(requestId, "job", [&](JsonWriter& writer) {
                writer.Key("jobId"); writer.String(record.id.c_str());
                writer.Key("operation"); writer.String(record.operation.c_str());
                writer.Key("resumed"); writer.Bool(resumed);
            });
        });
        {
            std::lock_guard lock(queueMutex);
            activeRequestId = requestId;
            activePausable = !options.preview && (options.action == CommandAction::Convert ||
                options.action == CommandAction::Repair || options.action == CommandAction::Catalog ||
                options.action == CommandAction::Resume ||
                (options.action == CommandAction::Jobs && options.jobsCommand == "retry"));
        }
        emit(requestId, "started");
        std::string operation;
        getString(request, "operation", operation, true, error);
        std::string progressOperation = operation;
        double resumedFraction = 0;
        if (options.action == CommandAction::Resume) {
            if (const auto record = Jobs::LoadRecord(options.jobId)) {
                progressOperation = record->operation;
                if (record->total > 0) {
                    resumedFraction = static_cast<double>((std::min)(record->completed, record->total)) /
                        static_cast<double>(record->total);
                }
            }
        }
        RunLogging::ConfigureOperationProgress(progressOperation, options.preview,
            options.duplicateQuarantinePaths.size(), resumedFraction);
        RunLogging::SetProgressEventHandler([&output, &outputMutex, requestId](
            std::string message, RunLogging::ProgressSnapshot progress) {
            std::lock_guard lock(outputMutex);
            writeEvent(output, requestId, "progress", [&](JsonWriter& writer) {
                writer.Key("message");
                writer.String(message.c_str(), static_cast<rapidjson::SizeType>(message.size()));
                writer.Key("progress"); writer.StartObject();
                const auto string = [&](const char* key, const std::string& value) {
                    writer.Key(key); writer.String(value.data(), static_cast<rapidjson::SizeType>(value.size()));
                };
                string("phase", progress.phase);
                string("label", progress.label);
                string("unit", progress.unit);
                string("detail", progress.detail);
                string("state", progress.state);
                writer.Key("phaseId"); writer.Uint64(progress.phaseId);
                writer.Key("sequence"); writer.Uint64(progress.sequence);
                writer.Key("elapsedMs"); writer.Uint64(progress.elapsedMs);
                writer.Key("phaseElapsedMs"); writer.Uint64(progress.phaseElapsedMs);
                writer.Key("completed"); writer.Uint64(progress.completed);
                writer.Key("total");
                if (progress.total) writer.Uint64(*progress.total); else writer.Null();
                writer.Key("etaMs");
                if (progress.etaMs) writer.Uint64(*progress.etaMs); else writer.Null();
                if (progress.estimatedFraction) {
                    writer.Key("estimatedFraction"); writer.Double(*progress.estimatedFraction);
                }
                writer.Key("overallFraction"); writer.Double(progress.overallFraction);
                if (progress.item) {
                    const auto& item = *progress.item;
                    writer.Key("item"); writer.StartObject();
                    string("path", item.path);
                    string("stage", item.stage);
                    if (item.index) { writer.Key("index"); writer.Uint64(*item.index); }
                    if (item.total) { writer.Key("total"); writer.Uint64(*item.total); }
                    if (item.fraction) { writer.Key("fraction"); writer.Double(*item.fraction); }
                    writer.EndObject();
                }
                writer.EndObject();
            });
        });
        std::string text;
        std::mutex diagnosticMutex;
        std::vector<RunLogging::Diagnostic> diagnostics;
        bool diagnosticsOmitted = false;
        RunLogging::SetDiagnosticHandler([&](RunLogging::Diagnostic diagnostic) {
            std::lock_guard lock(diagnosticMutex);
            if (diagnostics.size() < 32) diagnostics.push_back(std::move(diagnostic));
            else diagnosticsOmitted = true;
        });
        std::vector<RunLogging::CatalogRescanSummary> catalogSummaries;
        RunLogging::SetCatalogSummaryHandler([&](RunLogging::CatalogRescanSummary summary) {
            std::lock_guard lock(diagnosticMutex);
            catalogSummaries.push_back(std::move(summary));
        });
        int exitCode = 1;
        try {
            exitCode = runOperation(options, text);
        }
        catch (const std::exception& exception) {
            text += std::string("Worker command failed: ") + exception.what() + "\n";
            std::lock_guard lock(diagnosticMutex);
            diagnostics.push_back({ "worker-exception", exception.what(), {}, {}, false });
        }
        RunLogging::SetDiagnosticHandler({});
        RunLogging::SetCatalogSummaryHandler({});
        RunLogging::SetProgressEventHandler({});
        Jobs::SetJobStartedHandler({});
        {
            std::lock_guard lock(queueMutex);
            finishedRequests.insert(requestId);
            activeRequestId.clear();
            activePausable = false;
        }
        // Exit code 3: the run stopped at a pause request and its job stays resumable.
        const bool paused = exitCode == 3 && !jobId.empty();
        if (!text.empty()) {
            std::lock_guard lock(outputMutex);
            writeEvent(output, requestId, "output", [&text](JsonWriter& writer) {
                writer.Key("stream");
                writer.String("stdout");
                writer.Key("text");
                writer.String(text.c_str(), static_cast<rapidjson::SizeType>(text.size()));
            });
        }
        std::lock_guard lock(outputMutex);
        writeEvent(output, requestId, "completed", [&](JsonWriter& writer) {
            writer.Key("exitCode");
            writer.Int(exitCode);
            writer.Key("status");
            writer.String(exitCode == 0 ? "succeeded" : paused ? "paused" : "failed");
            if (!jobId.empty()) {
                writer.Key("jobId");
                writer.String(jobId.c_str());
            }
            if (!paused && (exitCode != 0 || !diagnostics.empty())) {
                if (diagnosticsOmitted) diagnostics.push_back({ "additional-errors",
                    "Additional errors were recorded. Open the session log for the remaining details.", {}, {}, false });
                writer.Key("diagnostics"); writer.StartArray();
                for (const auto& diagnostic : diagnostics) {
                    writer.StartObject();
                    const auto string = [&](const char* key, const std::string& value) {
                        writer.Key(key); writer.String(value.data(), static_cast<rapidjson::SizeType>(value.size()));
                    };
                    string("code", diagnostic.code);
                    string("message", diagnostic.message);
                    if (!diagnostic.path.empty()) string("path", diagnostic.path);
                    writer.Key("actions"); writer.StartArray();
                    for (const auto& action : diagnostic.actions) {
                        writer.String(action.data(), static_cast<rapidjson::SizeType>(action.size()));
                    }
                    writer.EndArray();
                    if (diagnostic.chooseOutput) string("recovery", "chooseOutput");
                    writer.EndObject();
                }
                writer.EndArray();
            }
            if (!catalogSummaries.empty()) {
                writer.Key("catalogSummaries"); writer.StartArray();
                for (const auto& summary : catalogSummaries) {
                    writer.StartObject();
                    writer.Key("libraryId"); writer.String(summary.libraryId.c_str(),
                        static_cast<rapidjson::SizeType>(summary.libraryId.size()));
                    writer.Key("mode"); writer.String(summary.mode.c_str());
                    writer.Key("reusedTracks"); writer.Uint64(summary.reusedTracks);
                    writer.Key("readTracks"); writer.Uint64(summary.readTracks);
                    writer.Key("removedFiles"); writer.Uint64(summary.removedFiles);
                    writer.EndObject();
                }
                writer.EndArray();
            }
        });
    }
    reader.join();
    return 0;
}
