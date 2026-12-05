#pragma once

#include <cstddef>
#include <set>
#include <string>
#include <vector>
#include "ConversionOptions.h"
#include "RepairCategoryOptions.h"

enum class CommandAction
{
    None,
    Convert,
    Repair,
    Scan,
    Duplicates,
    ListCatalogs,
    RemoveCatalog,
    DatabaseImport,
    InitializeConfig,
    InitializeDefaultConfig,
    ReadConfiguration,
    CheckConfigurationUpgrade,
    MigrateConfiguration,
    ValidateConfiguration,
    SaveConfiguration,
    Resume,
    Jobs
};

struct CommandLineOptions
{
    CommandAction action{ CommandAction::None };
    std::string inputPath;
    std::string outputDirectory;
    std::string configPath;
    std::string configRevision;
    std::string configurationPatch;
    std::string logLevel;
    std::string reportPath;
    std::vector<std::string> duplicateJsonDirectories;
    std::set<std::string> repairRules;
    RepairCategoryOptions::Overrides repairCategories;
    std::vector<std::string> duplicateQuarantinePaths;
    // Worker-only: move selected duplicates out of the source library instead of copying them.
    bool duplicateMoveSources{ false };
    std::size_t repairJobs{ 4 };
    bool repairDryRun{ false };
    bool legacyRepairProgress{ false };
    bool repairRemoveId3v1{ false };
    bool preview{ false };
    bool outputDirectorySpecified{ false };
    bool configPathSpecified{ false };
    bool overwrite{ false };
    bool noMetadataSidecar{ false };
    bool openDuplicateFolders{ false };
    bool fullRescan{ false };
    bool archiveFlacMetadata{ false };
    bool noArchiveFlacMetadata{ false };
    std::string scanTier{ "catalog" };
    bool scanTierSpecified{ false };
    // Persistent jobs (F-014): resume <id>, jobs list|dismiss|retry.
    std::string jobId;
    std::string jobsCommand;
    bool jobsAll{ false };
    bool jobsJson{ false };
    bool skipSuspect{ false };
    bool acceptJobChanges{ false };
    int resumeJobs{ -1 };
    // Job-replay only: output library folder name when it differs from the input folder name
    // (menu libraries named by mediaName). Not a CLI or worker parameter.
    std::string outputName;
    // Repair and scan bindings; conversion carries its own in conversion.job.
    Jobs::JobBinding repairJob{};
    Jobs::JobBinding scanJob{};
    ConversionOptions conversion;
};

int ParseCommandLine(int argc, const char* const argv[], CommandLineOptions& options);
