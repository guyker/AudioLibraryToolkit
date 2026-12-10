#include "ApplicationServices.h"

#include <algorithm>
#include <cctype>
#include <iostream>
#include <optional>
#include <ranges>
#include <set>
#include <sstream>
#include <system_error>

#include <spdlog/spdlog.h>

#include "AppSettings.h"
#include "AudioRepair.h"
#include "CatalogDatabase.h"
#include "CommonUtils.h"
#include "FFmpeg.h"
#include "FolderConvert.h"
#include "JobInvocation.h"
#include "JobJournal.h"
#include "OutputLayout.h"
#include "PlatformUtils.h"
#include "RunLogging.h"

namespace
{
namespace fs = std::filesystem;

std::string pathToUtf8(const fs::path& path)
{
    return CommonUtils::path_to_utf8(path);
}

fs::path pathFromUtf8(const std::string& path)
{
    return CommonUtils::path_from_utf8(path);
}

bool resolveRepairCatalogCandidates(const CommandLineOptions& options, const fs::path& input,
    const AppSettingsJson& settings, AudioRepair::CatalogCandidateFilter& filter)
{
    const auto databasePath = settings.CatalogDatabasePath.empty()
        ? PlatformUtils::UserConfigDirectory() / "catalog.sqlite"
        : pathFromUtf8(settings.CatalogDatabasePath);
    std::error_code databaseError;
    const auto databaseIdentity = fs::weakly_canonical(databasePath, databaseError);
    if (databaseError) {
        spdlog::error("Cannot identify the catalog database for targeted repair: {}.", databaseError.message());
        return false;
    }
    if (!options.repairCatalogDatabasePath.empty()) {
        std::error_code equivalentError;
        if (!fs::equivalent(databaseIdentity, pathFromUtf8(options.repairCatalogDatabasePath), equivalentError) ||
            equivalentError) {
            spdlog::error("Catalog-guided repair is bound to a different catalog database; start a new repair.");
            return false;
        }
    }
    std::vector<CatalogLibraryInfo> libraries;
    if (!CatalogDatabase::ListLibraries(databasePath, libraries, settings.CatalogStorageKind)) return false;
    const auto library = std::ranges::find(libraries, options.repairCatalogLibraryId,
        &CatalogLibraryInfo::libraryUid);
    if (library == libraries.end() || library->lifecycleState != "active" ||
        library->latestRunId.empty()) {
        spdlog::error("Catalog-guided repair requires an active library with a committed full scan.");
        return false;
    }
    std::error_code ec;
    if (!fs::equivalent(input, library->currentRoot, ec) || ec) {
        spdlog::error("Catalog-guided repair input must be the exact source root of catalog '{}'.",
            options.repairCatalogLibraryId);
        return false;
    }
    if (options.repairCatalogGeneration && *options.repairCatalogGeneration != library->generation) {
        spdlog::error("Catalog '{}' changed since this targeted repair job was created; refresh its finding "
            "selection and start a new repair.", options.repairCatalogLibraryId);
        return false;
    }
    if (!options.repairCatalogRunId.empty() && options.repairCatalogRunId != library->latestRunId) {
        spdlog::error("Catalog '{}' has a different committed scan run than this targeted repair job; refresh its "
            "finding selection and start a new repair.", options.repairCatalogLibraryId);
        return false;
    }

    DirectoryContentEntryList albums;
    const std::vector<std::string> selectedLibraries{ options.repairCatalogLibraryId };
    const std::vector<CatalogLibraryInfo> expected{ *library };
    if (!CatalogDatabase::ReadAlbums(databasePath, selectedLibraries, albums,
            settings.CatalogStorageKind, expected)) return false;

    const std::set<std::string> requestedCodes(options.repairCatalogFindingCodes.begin(),
        options.repairCatalogFindingCodes.end());
    std::set<std::string> matchedCodes;
    filter = {};
    filter.libraryId = library->libraryUid;
    filter.runId = library->latestRunId;
    filter.databasePath = pathToUtf8(databaseIdentity);
    filter.generation = library->generation;
    filter.findingCodes.assign(requestedCodes.begin(), requestedCodes.end());
    std::size_t unsupportedCandidates = 0;
    const auto sourceRoot = fs::absolute(input, ec).lexically_normal();
    if (ec) {
        spdlog::error("Cannot resolve repair input path: {}", ec.message());
        return false;
    }
    for (const auto& album : albums) {
        const auto albumRelative = album.path.path().lexically_relative(library->currentRoot);
        if (albumRelative.empty() || albumRelative.is_absolute() ||
            std::ranges::any_of(albumRelative, [](const fs::path& component) {
                return component == "..";
            })) {
            spdlog::error("Catalog contains an album path outside the selected source root.");
            return false;
        }
        for (const auto& track : album.trackList) {
            if (!track.catalogRecord) continue;
            if (SourceFolderScope::Excludes(options.excludedFolders,
                    (albumRelative / track.trackPath).lexically_normal())) continue;
            bool selected = false;
            for (const auto& finding : track.catalogRecord->findings) {
                if (requestedCodes.contains(finding.code)) {
                    matchedCodes.insert(finding.code);
                    selected = true;
                }
            }
            if (!selected) continue;
            if (track.trackPath.empty() || track.trackPath.is_absolute() ||
                std::ranges::any_of(track.trackPath, [](const fs::path& component) {
                    return component == "..";
                })) {
                spdlog::error("Catalog contains an unsafe track path for guided repair.");
                return false;
            }
            const auto candidate = (sourceRoot / albumRelative / track.trackPath).lexically_normal();
            if (RepairRules::IsSupportedFile(candidate)) {
                filter.paths.insert(candidate);
            } else {
                ++unsupportedCandidates;
            }
        }
    }
    for (const auto& code : requestedCodes) {
        if (!matchedCodes.contains(code)) {
            spdlog::error("No current catalog records carry finding code '{}'.", code);
            return false;
        }
    }
    if (filter.paths.empty()) {
        spdlog::error("Selected catalog findings match {} file(s), but none are supported by FLAC/MP3 repair.",
            unsupportedCandidates);
        return false;
    }
    return true;
}

int configurationFailure(const std::string& message)
{
    std::cerr << message << '\n';
    RunLogging::RecordError(message);
    RunLogging::EmitDiagnostic({ "configuration-error", message, {},
        { "Check the selected configuration file in Settings or use --config <file> on the command line. Correct the reported setting before retrying." }, false });
    return 1;
}

int jobFailure(const std::string& message)
{
    std::cerr << message << '\n';
    RunLogging::RecordError(message);
    return 1;
}

// Exit code of a run stopped by a pause request; the job stays resumable.
constexpr int PausedExitCode = 3;

// Gives a new convert/repair run a persistent job, or checks that a resumed one still matches its configuration.
bool bindJob(Jobs::JobBinding& job, const CommandLineOptions& options, const fs::path& outputRoot,
    const std::optional<fs::path>& explicitConfigPath, const AppSettingsJson& settings)
{
    if (job.id.empty()) {
        std::string error;
        const auto configPath = AppSettingsJson::ResolveConfigPath(explicitConfigPath, error);
        job.invocation = JobInvocation::Serialize(options, outputRoot, configPath);
        job.id = Jobs::NewJobId(options.action == CommandAction::Convert ? "convert"
            : options.action == CommandAction::Catalog ? "catalog" : "repair");
        job.fingerprint = JobInvocation::Fingerprint(job.invocation, settings);
        job.resume = false;
        return true;
    }
    if (!job.resume) return true;
    const auto current = JobInvocation::Fingerprint(job.invocation, settings);
    if (current == job.fingerprint) return true;
    if (options.action == CommandAction::Catalog) {
        if (JobInvocation::MatchesLegacyCatalogFingerprint(job.invocation, settings, job.fingerprint)) {
            job.fingerprint = current;
            return true;
        }
        jobFailure("Catalog job " + job.id + " was started with different settings. "
            "Restore them before resuming, or dismiss this job before starting a new catalog run. "
            "Dismissing discards its saved progress.");
        return false;
    }
    if (!options.acceptJobChanges) {
        jobFailure("Job " + job.id + " was started with a different configuration (output-shaping settings changed). "
            "Resuming would mix outputs made with different settings. Restore the configuration, or resume with "
            "--accept-changes to continue with the current settings.");
        return false;
    }
    spdlog::warn("Job {}: configuration changed since it started; continuing with the current settings "
        "(--accept-changes).", job.id);
    job.acceptChanges = true;
    job.fingerprint = current;
    return true;
}

std::string describeRecord(const Jobs::JobRecord& record)
{
    std::ostringstream text;
    text << record.id << "  [" << record.status << "]  " << record.operation << "  "
         << record.completed << "/" << record.total << " done";
    if (record.failed > 0) text << ", " << record.failed << " failed";
    text << "\n    Source: " << record.input << "\n    Output: " << record.output
         << "\n    Updated: " << record.updated;
    if (!record.pauseReason.empty() && record.status == "paused") text << " (paused: " << record.pauseReason << ")";
    if (!record.lastItem.empty()) text << "\n    Last item: " << record.lastItem;
    for (const auto& suspect : record.suspects) text << "\n    Suspect (stopped earlier sessions): " << suspect;
    return text.str();
}

std::string nextStep(const Jobs::JobRecord& record)
{
    if (record.status == "running") return "running in process " + std::to_string(record.pid);
    if (record.status == "stale") return "reconnect the output drive or restore the original output folder, then list "
        "jobs again. If recovery data is gone: AudioLibraryToolkit jobs dismiss " + record.id;
    if (record.status == "failed-items") return "retry the failed files: AudioLibraryToolkit jobs retry " + record.id;
    return "continue: AudioLibraryToolkit resume " + record.id;
}

int resumeJob(const CommandLineOptions& options)
{
    const auto record = Jobs::LoadRecord(options.jobId);
    if (!record) {
        return jobFailure("No unfinished job '" + options.jobId + "'. List them with: AudioLibraryToolkit jobs list");
    }
    if (record->status == "running") {
        return jobFailure("Job " + record->id + " is still running (process " + std::to_string(record->pid) + ").");
    }
    if (record->status == "stale") {
        return jobFailure("Job " + record->id + " cannot be resumed: its output no longer carries the in-progress "
            "marker. Dismiss it with: AudioLibraryToolkit jobs dismiss " + record->id);
    }
    if (record->status == "failed-items") {
        return jobFailure("Job " + record->id + " completed with failed files. Retry them with: "
            "AudioLibraryToolkit jobs retry " + record->id);
    }
    CommandLineOptions resumed;
    std::string error;
    if (!JobInvocation::Parse(record->invocation, resumed, error)) {
        return jobFailure("Job " + record->id + " has an unreadable request: " + error);
    }
    auto& binding = resumed.action == CommandAction::Convert ? resumed.conversion.job
        : resumed.action == CommandAction::Catalog ? resumed.catalogJob : resumed.repairJob;
    binding.id = record->id;
    binding.invocation = record->invocation;
    binding.fingerprint = record->fingerprint;
    binding.resume = true;
    binding.skipSuspects = options.skipSuspect;
    binding.retryItems = record->retryItems;
    resumed.acceptJobChanges = options.acceptJobChanges;
    // One-off authorization for this session only; the saved invocation keeps its original value.
    if (resumed.action == CommandAction::Catalog && options.allowMassRemoval) resumed.allowMassRemoval = true;
    // Session-only error policy; it is not part of the job fingerprint and the saved invocation keeps its own.
    if (options.resumeContinueOnError) {
        if (resumed.action == CommandAction::Convert) {
            resumed.conversion.continueOnError = *options.resumeContinueOnError;
            resumed.conversion.maxErrors = options.resumeMaxErrors;
        }
        else if (resumed.action == CommandAction::Catalog) {
            resumed.catalogContinueOnError = *options.resumeContinueOnError;
            resumed.maxErrors = options.resumeMaxErrors;
        }
        else {
            return jobFailure("Job " + record->id + " is a " + record->operation +
                " job; an error policy can be changed only when resuming convert or catalog jobs.");
        }
        spdlog::info("Job {}: this session uses error policy {}{}.", record->id,
            *options.resumeContinueOnError ? "continue" : "stop",
            options.resumeMaxErrors && *options.resumeMaxErrors > 0
                ? " (pause after " + std::to_string(*options.resumeMaxErrors) + " failures)" : std::string());
    }
    resumed.interactiveCatalogResume = options.interactiveCatalogResume;
    resumed.logLevel = options.logLevel;
    if (options.resumeJobs != -1) {
        if (resumed.action == CommandAction::Convert) resumed.conversion.jobs = options.resumeJobs;
        else if (resumed.action == CommandAction::Repair)
            resumed.repairJobs = static_cast<std::size_t>((std::max)(1, options.resumeJobs));
    }
    if (!record->suspects.empty() && !options.skipSuspect) {
        spdlog::warn("Job {}: {} file(s) were active when earlier sessions stopped; add --skip-suspect to set "
            "them aside if a file keeps crashing the run.", record->id, record->suspects.size());
    }
    std::cout << "Resuming job " << record->id << " (" << record->operation << ", " << record->completed << "/"
              << record->total << " done).\n";
    spdlog::info("Resuming job {} ({}), status {}.", record->id, record->operation, record->status);
    return ApplicationServices::Run(resumed);
}

int manageJobs(const CommandLineOptions& options)
{
    if (options.jobsCommand == "list") {
        std::size_t shown = 0;
        for (const auto& record : Jobs::ListRecords()) {
            if (record.status == "stale" && !options.jobsAll) continue;
            ++shown;
            if (options.jobsJson) {
                std::cout << Jobs::RecordJson(record) << '\n';
                continue;
            }
            std::cout << describeRecord(record) << "\n    Next: " << nextStep(record) << "\n";
        }
        if (shown == 0 && !options.jobsJson) std::cout << "No unfinished work.\n";
        return 0;
    }
    const auto record = Jobs::LoadRecord(options.jobId);
    if (!record) return jobFailure("No unfinished job '" + options.jobId + "'.");
    if (record->status == "running") {
        return jobFailure("Job " + record->id + " is still running (process " + std::to_string(record->pid) + ").");
    }
    if (options.jobsCommand == "dismiss") {
        std::string error;
        if (!Jobs::RemoveRecord(record->id, error)) return jobFailure("Cannot dismiss job " + record->id + ": " + error);
        std::cout << "Dismissed job " << record->id << ". Its output folder was not changed: " << record->output << '\n';
        if ((record->operation == "convert" || record->operation == "repair") && record->status != "failed-items") {
            std::cout << "If the output still carries its in-progress marker, choose another output folder or "
                         "resolve the marker before running the same operation into it again.\n";
        }
        return 0;
    }
    if (options.jobsCommand == "retry") {
        if (record->status != "failed-items") {
            return jobFailure("Job " + record->id + " has no failed-files list (status " + record->status + "). " +
                nextStep(*record));
        }
        CommandLineOptions retry;
        std::string error;
        if (!JobInvocation::Parse(record->invocation, retry, error)) {
            return jobFailure("Job " + record->id + " has an unreadable request: " + error);
        }
        if (retry.action != CommandAction::Convert) {
            return jobFailure("Only conversion jobs keep a failed-files list.");
        }
        // Update mode keeps every verified output and redoes only missing or failed files.
        retry.overwrite = false;
        retry.conversion.updateExisting = true;
        retry.logLevel = options.logLevel;
        if (record->failedItems.empty()) {
            return jobFailure("Job " + record->id + " does not contain failed destination identities, so it cannot "
                "be retried safely. Keep this record and run a new conversion after checking its audit report.");
        }
        retry.conversion.job.retryItems = record->failedItems;
        std::cout << "Retrying the failed files of job " << record->id << " in update mode.\n";
        const int result = ApplicationServices::Run(retry);
        if (result == 0) {
            std::string removeError;
            if (!Jobs::RemoveRecord(record->id, removeError)) {
                return jobFailure("The retry completed, but the original failed-job record could not be removed: " +
                    removeError);
            }
        }
        return result;
    }
    return 2;
}
}

std::string ApplicationServices::DescribeJob(const Jobs::JobRecord& record)
{
    return describeRecord(record);
}

std::string ApplicationServices::NextJobStep(const Jobs::JobRecord& record)
{
    return nextStep(record);
}

Jobs::JobBinding ApplicationServices::NewJob(const CommandLineOptions& options, const fs::path& outputRoot)
{
    Jobs::JobBinding job;
    const auto settings = AppSettingsJson::AppSetting();
    if (!settings) return job;
    if (!bindJob(job, options, outputRoot, std::nullopt, *settings)) job = {};
    return job;
}

int ApplicationServices::Run(const CommandLineOptions& options)
{
    try {
        if (options.action == CommandAction::InitializeConfig) {
            const auto configPath = options.configPathSpecified
                ? pathFromUtf8(options.configPath)
                : PlatformUtils::UserConfigDirectory() / AppSettingsJson::DefaultConfigFileName;
            std::istringstream input(options.outputDirectory + "\n" + options.inputPath + "\n");
            std::ostringstream output;
            std::string error;
            if (!AppSettingsJson::CreateInitialConfiguration(configPath,
                    AppSettingsJson::FindDefaultConfigTemplate(), true, input, output, error)) {
                return configurationFailure("Configuration setup failed: " + error);
            }
            std::cout << output.str();
            return 0;
        }

        std::optional<fs::path> explicitConfigPath;
        if (options.configPathSpecified) {
            explicitConfigPath = pathFromUtf8(options.configPath);
        }
        if (options.action == CommandAction::InitializeDefaultConfig) {
            std::string error;
            const auto path = AppSettingsJson::ResolveConfigPath(explicitConfigPath, error);
            if (path.empty() || !AppSettingsJson::CreateDefaultConfiguration(path, error)) {
                return configurationFailure("Configuration setup failed: " + error);
            }
            std::cout << "Default configuration created at " << pathToUtf8(path) << ".\n";
            return 0;
        }
        if (options.action == CommandAction::CheckConfigurationUpgrade ||
            options.action == CommandAction::MigrateConfiguration) {
            std::string result, error;
            if (!AppSettingsJson::UpgradeConfiguration(explicitConfigPath,
                    options.action == CommandAction::MigrateConfiguration ? std::optional{options.configRevision}
                        : std::nullopt, result, error)) {
                return configurationFailure("Configuration upgrade error: " + error);
            }
            std::cout << result;
            return 0;
        }
        if (options.action == CommandAction::ReadConfiguration) {
            std::string snapshot;
            std::string error;
            if (!AppSettingsJson::ReadConfigurationSnapshot(explicitConfigPath, snapshot, error)) {
                return configurationFailure("Configuration error: " + error);
            }
            std::cout << snapshot;
            return 0;
        }
        if (options.action == CommandAction::ValidateConfiguration ||
            options.action == CommandAction::SaveConfiguration) {
            std::string snapshot;
            std::string error;
            if (!AppSettingsJson::ApplyConfigurationPatch(explicitConfigPath, options.configRevision,
                    options.configurationPatch, options.action == CommandAction::SaveConfiguration,
                    snapshot, error)) {
                return configurationFailure("Configuration error: " + error);
            }
            std::cout << snapshot;
            return 0;
        }
        if (options.action == CommandAction::Resume) {
            return resumeJob(options);
        }
        if (options.action == CommandAction::Jobs) {
            return manageJobs(options);
        }
        std::string configurationError;
        const auto settings = AppSettingsJson::LoadForCommandLine(explicitConfigPath, configurationError);
        if (!settings) {
            return configurationFailure("Configuration error: " + configurationError);
        }
        if (options.action == CommandAction::Repair && options.repairDryRun)
            RunLogging::SetConsoleToStderr(!(options.legacyRepairProgress && settings->RepairCategories.Legacy()));

        if (options.action != CommandAction::Duplicates && options.action != CommandAction::TrackDuplicates &&
            options.action != CommandAction::ListCatalogs && options.action != CommandAction::ListSourceFolders &&
            options.action != CommandAction::ForgetCatalog &&
            options.action != CommandAction::DeleteCatalog && options.action != CommandAction::Database &&
            !options.outputDirectorySpecified &&
            (settings->OutDirectory.empty() || std::ranges::all_of(settings->OutDirectory,
                [](unsigned char ch) { return std::isspace(ch) != 0; }))) {
            const std::string error = "Set OutDirectory in the configuration file or pass --output-dir.";
            return configurationFailure("Configuration error: " + error);
        }

        auto fileLogLevel = static_cast<spdlog::level::level_enum>(settings->LogLevel);
        if (options.logLevel == "info") fileLogLevel = spdlog::level::info;
        else if (options.logLevel == "debug") fileLogLevel = spdlog::level::debug;
        else if (options.logLevel == "trace") fileLogLevel = spdlog::level::trace;
        RunLogging::SetFileLevel(fileLogLevel);
        FFmpeg::initialize_ffmpeg_logging();

        const fs::path inputPath = pathFromUtf8(options.inputPath);
        const fs::path outputRoot = options.outputDirectorySpecified
            ? pathFromUtf8(options.outputDirectory)
            : pathFromUtf8(settings->OutDirectory);
        if (!inputPath.empty() && options.action != CommandAction::Catalog) {
            spdlog::info("Source folder: '{}'.",
                pathToUtf8(fs::absolute(inputPath).lexically_normal()));
        }

        switch (options.action) {
        case CommandAction::Convert: {
            std::error_code ec;
            const auto absoluteInput = fs::absolute(inputPath, ec).lexically_normal();
            const auto name = absoluteInput.filename().empty()
                ? absoluteInput.parent_path().filename() : absoluteInput.filename();
            if (ec || name.empty() || name == "." || name == "..") {
                spdlog::error("Conversion input must have a library folder name.");
                return 1;
            }
            auto conversion = options.conversion;
            const fs::path outputName = options.outputName.empty() ? name : pathFromUtf8(options.outputName);
            if (!conversion.preset.empty()) {
                const auto* preset = settings->FindPreset(conversion.preset);
                if (!preset) {
                    std::string names;
                    for (const auto& configured : settings->Presets) {
                        names += (names.empty() ? "" : ", ") + configured.Name;
                    }
                    return configurationFailure("Configuration error: unknown preset '" + conversion.preset +
                        "'. Configured presets: " + (names.empty() ? "none" : names) + ".");
                }
                std::string presetError;
                if (!ApplyConversionPreset(*preset, conversion, presetError)) {
                    return configurationFailure("Configuration error: " + presetError);
                }
                spdlog::info("Conversion preset '{}' ({}).", preset->Name, AudioTargetKey(preset->Target));
            }
            std::string sidecarError;
            if (options.noMetadataSidecar && options.metadataSidecar &&
                *options.metadataSidecar != MetadataSidecarFormat::None) {
                return configurationFailure(
                    "Configuration error: noMetadataSidecar cannot be combined with a metadata sidecar format.");
            }
            const auto sidecarFormat = settings->MetadataSidecars.Resolve(conversion.target,
                options.metadataSidecar ? options.metadataSidecar
                    : options.noMetadataSidecar ? std::optional(MetadataSidecarFormat::None) : std::nullopt,
                sidecarError);
            if (!sidecarFormat) {
                return configurationFailure("Configuration error: " + sidecarError);
            }
            conversion.sidecarFormat = *sidecarFormat;
            spdlog::info("Metadata sidecars: {} ({}).", MetadataSidecarFormatKey(*sidecarFormat),
                options.metadataSidecar ? "this run only" : options.noMetadataSidecar ? "turned off for this run"
                    : "from configuration");
            if (options.preview) {
                FolderConversionPlan plan;
                if (FolderConvert::PrepareConversion(
                        inputPath, OutputLayout::Conversion(outputRoot, conversion.target, name),
                        options.overwrite, conversion, plan) != 0) {
                    return 1;
                }
                std::cout << "Conversion preview:\n";
                if (!conversion.preset.empty()) std::cout << "  Preset: " << conversion.preset << '\n';
                std::cout
                    << "  Source: " << pathToUtf8(plan.input) << '\n'
                    << "  Output: " << pathToUtf8(plan.output) << '\n'
                    << "  Audio conversions: " << plan.audio.size() << '\n'
                    << "  Companion files copied: " << plan.companions.size() << '\n'
                    << "  Directories planned: " << plan.directories.size() << '\n'
                    << "  Unchanged audio skipped: " << plan.skippedAudio.size() << '\n'
                    << "  Parallel jobs: " << plan.workers << '\n'
                    << "  On file failure: " << (plan.continueOnError ? "record and continue" : "stop") << '\n'
                    << "  Metadata sidecars: " << MetadataSidecarFormatKey(conversion.sidecarFormat)
                    << (options.metadataSidecar || options.noMetadataSidecar ? " (this run only)" : " (configuration)")
                    << '\n';
                if (plan.update) {
                    std::cout << "  Up to date (kept): " << plan.upToDateAudio.size() << " audio, "
                        << plan.upToDateCompanions.size() << " companion\n";
                    std::cout << "  Unverified outputs: " << plan.unverifiedOutputs.size()
                        << " (profile mismatches: " << plan.profileMismatches.size()
                        << "); orphan outputs, never deleted: " << plan.orphanOutputs.size() << '\n';
                    if (!plan.unverifiedOutputs.empty() &&
                        conversion.updateUnverifiedOutputPolicy == UpdateUnverifiedOutputPolicy::Unspecified) {
                        std::cout << "  Choose --unverified-output rebuild or keep before execution.\n";
                    }
                }
                if (IsLossyTarget(conversion.target)) {
                    const auto counts = FolderConvert::CountTagIssues(plan);
                    for (const auto kind : Mp3TagIssues::AllKinds) {
                        const auto count = counts[static_cast<std::size_t>(kind)];
                        if (count != 0) {
                            std::cout << "  Tag issue: " << Mp3TagIssues::Name(kind)
                                << " (" << count << " file(s))";
                            const auto action = conversion.tagIssues.Get(kind);
                            if (action == Mp3TagIssues::Action::Unresolved &&
                                settings->TagIssueResolution == "auto") {
                                std::cout << " - configured automatic recommendation";
                            }
                            else if (action == Mp3TagIssues::Action::Unresolved) {
                                std::cout << " - requires a choice or configured automatic policy";
                            }
                            else {
                                std::cout << " - " << Mp3TagIssues::ActionLabel(kind, action);
                            }
                            std::cout << '\n';
                        }
                    }
                }
                if (FolderConvert::ReportDestinationConflicts(plan)) {
                    std::cerr << "Preview is blocked by destination conflicts; no work was started.\n";
                    return 1;
                }
                return 0;
            }
            if (!bindJob(conversion.job, options, outputRoot, explicitConfigPath, *settings)) return 1;
            const int result = FolderConvert::ConvertAudioFolderToOutput(
                inputPath, OutputLayout::Conversion(outputRoot, conversion.target, outputName),
                options.overwrite, conversion, settings->TagIssueResolution == "auto");
            return result == 0 ? 0 : result == FolderConvert::PausedResult ? PausedExitCode : 1;
        }

        case CommandAction::Repair: {
            std::error_code ec;
            const auto absoluteInput = fs::absolute(inputPath, ec).lexically_normal();
            const auto name = absoluteInput.filename().empty()
                ? absoluteInput.parent_path().filename() : absoluteInput.filename();
            if (ec || name.empty() || name == "." || name == "..") {
                spdlog::error("Repair input must have a library folder name.");
                return 1;
            }
            AudioRepair::Plan plan;
            auto categories = options.repairCategories.Resolve(settings->RepairCategories);
            categories.recoverFlac = options.recoverFlac;
            const auto rules = RepairIntegrity::EffectiveRules(categories, options.repairRules, options.repairRemoveId3v1);
            const auto target = OutputLayout::Repair(outputRoot,
                options.outputName.empty() ? name : pathFromUtf8(options.outputName));
            auto repairOptions = options;
            std::optional<AudioRepair::CatalogCandidateFilter> candidateFilter;
            if (!repairOptions.repairCatalogLibraryId.empty()) {
                candidateFilter.emplace();
                if (!resolveRepairCatalogCandidates(repairOptions, inputPath, *settings, *candidateFilter)) {
                    return 1;
                }
                repairOptions.repairCatalogGeneration = candidateFilter->generation;
                repairOptions.repairCatalogDatabasePath = candidateFilter->databasePath;
                repairOptions.repairCatalogRunId = candidateFilter->runId;
            }
            auto job = options.repairJob;
            if (!options.preview && !options.repairDryRun &&
                !bindJob(job, repairOptions, outputRoot, explicitConfigPath, *settings)) {
                return 1;
            }
            if (!ApplicationServiceOperations::ValidateRepairOutput(target, settings->MediaDirectoryList)) {
                return 1;
            }
            std::error_code outputRootError;
            const bool outputRootExisted = fs::exists(outputRoot, outputRootError);
            const int preparation = AudioRepair::Prepare(inputPath, target, options.overwrite, rules, plan,
                options.repairJobs, options.repairDryRun, categories,
                options.preview ? Jobs::JobBinding{} : job, candidateFilter, options.excludedFolders,
                options.repairPaths);
            if (preparation == AudioRepair::PausedResult) return PausedExitCode;
            if (preparation != 0) {
                if (!job.resume && plan.jobRun && plan.jobRun->Active() &&
                    !plan.jobRun->Finished("abandoned")) {
                    spdlog::error("Could not discard the unused repair job state; its marker is retained for recovery.");
                }
                if (!job.resume && !outputRootError && !outputRootExisted) {
                    for (auto directory = target; !directory.empty();) {
                        std::error_code removeError;
                        if (!fs::remove(directory, removeError) || removeError) break;
                        if (directory == outputRoot) break;
                        const auto parent = directory.parent_path();
                        if (parent == directory) break;
                        directory = parent;
                    }
                }
                return 1;
            }
            if (options.preview) {
                const auto repairCount = std::count_if(plan.files.begin(), plan.files.end(),
                    [](const AudioRepair::PlannedFile& file) { return file.repair; });
                const auto reviewCount = std::count_if(plan.findings.begin(), plan.findings.end(),
                    [](const AudioRepair::Finding& finding) {
                        return finding.status == "manual-review" || finding.status == "unreadable";
                    });
                if (!options.repairPaths.empty()) {
                    std::cout << "Selected repair paths: " << options.repairPaths.size()
                        << ". Unselected audio is not inspected; unchanged companions may be copied.\n";
                }
                std::cout << "Repair preview:\n"
                    << "  " << RepairCategoryOptions::Summary(categories) << '\n'
                    << "  Source: " << pathToUtf8(plan.input) << '\n'
                    << "  Output: " << pathToUtf8(plan.output) << '\n'
                    << "  Files inspected: " << plan.inspectedFiles << '\n'
                    << "  Files to repair: " << repairCount << '\n'
                    << "  Findings requiring review: " << reviewCount << '\n'
                    << "  Existing destination conflicts: " << plan.conflicts.size() << '\n';
                if (plan.catalogCandidateFilter) {
                    std::cout << "  Catalog-selected files: " << plan.inspectedFiles
                        << " (unselected files were not inspected)\n";
                }
                ApplicationServiceOperations::PrintRepairFindings(plan);
                return AudioRepair::ReportDestinationConflicts(plan) ? 1 : 0;
            }
            if (options.repairDryRun) {
                return AudioRepair::PrintDryRunReport(plan);
            }
            std::cout << "Repair preview: " << pathToUtf8(plan.input) << '\n'
                << "  " << RepairCategoryOptions::Summary(categories) << '\n'
                << "  Output: " << pathToUtf8(plan.output) << '\n'
                << "  FLAC/MP3 files inspected: " << plan.inspectedFiles << '\n'
                << "  Files to repair: " << std::count_if(plan.files.begin(), plan.files.end(),
                    [](const AudioRepair::PlannedFile& file) { return file.repair; }) << '\n'
                << "  Unresolved findings: " << std::count_if(plan.findings.begin(), plan.findings.end(),
                    [](const AudioRepair::Finding& finding) {
                        return finding.status == "manual-review" || finding.status == "unreadable";
                    }) << '\n'
                << "  Existing destination conflicts: " << plan.conflicts.size() << '\n';
            if (plan.catalogCandidateFilter) {
                std::cout << "  Catalog-selected files: " << plan.inspectedFiles
                    << " (unselected files were not inspected)\n";
            }
            ApplicationServiceOperations::PrintRepairFindings(plan);
            const int result = AudioRepair::Execute(plan);
            std::cout << "Repair result: " << (result == 0 ? "completed" : result == AudioRepair::PausedResult ? "paused" :
                    result > 0 ? "needs review" : "failed")
                << "\n  " << RepairCategoryOptions::Summary(categories) << '\n';
            return result == 0 ? 0 : result == AudioRepair::PausedResult ? PausedExitCode : 1;
        }

        case CommandAction::Catalog: {
            const int result = ApplicationServiceOperations::Catalog(options, outputRoot,
                [&](Jobs::JobBinding& job, const CommandLineOptions& single) {
                    return bindJob(job, single, outputRoot, explicitConfigPath, *settings);
                });
            return result == 2 ? PausedExitCode : result;
        }
        case CommandAction::ListCatalogs:
            return ApplicationServiceOperations::ListSharedCatalogs(std::cout);
        case CommandAction::ListSourceFolders:
            return ApplicationServiceOperations::ListSourceFolders(options);

        case CommandAction::ForgetCatalog:
            return ApplicationServiceOperations::ForgetCatalog(options);

        case CommandAction::DeleteCatalog:
            return ApplicationServiceOperations::DeleteCatalog(options);
        case CommandAction::Database:
            return ApplicationServiceOperations::Database(options);

        case CommandAction::ExportCatalogCsv:
            return ApplicationServiceOperations::ExportCatalogCsv(options, outputRoot);

        case CommandAction::Duplicates:
        {
            if (!options.duplicateQuarantinePaths.empty() && outputRoot.empty()) {
                return configurationFailure(
                    "Configuration error: duplicate quarantine requires an output directory.");
            }
            return ApplicationServiceOperations::FindCatalogDuplicates(options, outputRoot);
        }

        case CommandAction::TrackDuplicates:
            return ApplicationServiceOperations::FindCatalogTrackDuplicates(options);

        default:
            return 2;
        }
    }
    catch (const fs::filesystem_error& error) {
        spdlog::error("Filesystem error: {}", error.what());
        return 1;
    }
    catch (const std::exception& error) {
        spdlog::error("Command failed: {}", error.what());
        return 1;
    }
}
