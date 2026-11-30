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
    DatabaseImport,
    InitializeConfig,
    InitializeDefaultConfig,
    ReadConfiguration,
    CheckConfigurationUpgrade,
    MigrateConfiguration,
    ValidateConfiguration,
    SaveConfiguration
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
    ConversionOptions conversion;
};

int ParseCommandLine(int argc, const char* const argv[], CommandLineOptions& options);
