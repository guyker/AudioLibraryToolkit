#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>
#include "catalog/CatalogDatabase.h"
#include "ConversionOptions.h"
#include "RepairCategoryOptions.h"

enum class CommandAction
{
    None,
    Convert,
    Repair,
    Catalog,
    Duplicates,
    TrackDuplicates,
    ListCatalogs,
    ListSourceFolders,
    ForgetCatalog,
    DeleteCatalog,
    ExportCatalogCsv,
    Database,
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
    std::vector<std::string> duplicateLibraryIds;
    std::vector<std::string> trackDuplicateLibraryIds;
    std::vector<std::string> exportLibraryIds;
    std::set<std::string> catalogExportFields{ "technical", "normalizedTags", "rawTags" };
    std::vector<std::string> catalogExportFindingCodes;
    std::string catalogExportFormat{ "csv" };
    std::string catalogExportAudioFormat{ "all" };
    std::string catalogMaintenanceLibraryId;
    std::string catalogMaintenanceGeneration;
    std::string catalogBackupPath;
    std::string catalogReplacementBackupPath;
    // Worker-only database maintenance: info, check, backup, statistics, missingFiles, optimize,
    // relocate, prune or restore.
    std::string databaseCommand;
    std::string databaseNewRoot;
    std::string databaseRestorePath;
    std::vector<std::string> databaseLibraryIds;
    std::vector<std::string> catalogLibraries;
    std::vector<CatalogReplacementApproval> replacementCatalogs;
    std::set<std::string> repairRules;
    SourceFolderScope::Folders repairPaths;
    std::string repairCatalogLibraryId;
    std::vector<std::string> repairCatalogFindingCodes;
    std::optional<std::uint64_t> repairCatalogGeneration;
    std::string repairCatalogDatabasePath;
    std::string repairCatalogRunId;
    RepairCategoryOptions::Overrides repairCategories;
    bool recoverFlac = false;
    std::vector<std::string> duplicateQuarantinePaths;
    std::size_t repairJobs{ 4 };
    bool repairDryRun{ false };
    bool legacyRepairProgress{ false };
    bool repairRemoveId3v1{ false };
    bool preview{ false };
    bool outputDirectorySpecified{ false };
    bool configPathSpecified{ false };
    bool overwrite{ false };
    bool noMetadataSidecar{ false };
    // Per-run sidecar choice; unset follows MetadataSidecars. Never written to the configuration.
    std::optional<MetadataSidecarFormat> metadataSidecar;
    bool openDuplicateFolders{ false };
    bool fullRescan{ false };
    // Catalog export of original FLAC metadata (none, binary, json or both) for this run.
    MetadataSidecarFormat flacMetadataArchive{ MetadataSidecarFormat::None };
    bool flacMetadataArchiveSpecified{ false };
    bool allowMassRemoval{ false };
    std::string scanTier{ "catalog" };
    bool scanTierSpecified{ false };
    std::map<std::string, bool> catalogGroupOverrides;
    std::vector<std::string> catalogGroupsToInclude;
    std::vector<std::string> catalogGroupsToExclude;
    bool exportCatalogJson{ false };
    // Catalog error policy for one run: record unreadable tracks and publish the rest; maxErrors (shared with
    // conversion.maxErrors for convert) stops the run once that many items failed (0 or unset: no limit).
    bool catalogContinueOnError{ false };
    std::optional<std::size_t> maxErrors;
    std::optional<std::uint64_t> catalogBaseGeneration; // Internal catalog job replay only.
    bool interactiveCatalogResume{ false };
    // Persistent jobs (F-014): resume <id>, jobs list|dismiss|retry.
    std::string jobId;
    std::string jobsCommand;
    bool jobsAll{ false };
    bool jobsJson{ false };
    bool skipSuspect{ false };
    bool acceptJobChanges{ false };
    int resumeJobs{ -1 };
    // Resume only: error policy for this session of a convert or catalog job; the saved request keeps its own.
    std::optional<bool> resumeContinueOnError;
    std::optional<std::size_t> resumeMaxErrors;
    // Job-replay only: output library folder name when it differs from the input folder name
    // (menu libraries named by mediaName). Not a CLI or worker parameter.
    std::string outputName;
    // Repair and catalog bindings; conversion carries its own in conversion.job.
    Jobs::JobBinding repairJob{};
    Jobs::JobBinding catalogJob{};
    ConversionOptions conversion;
    SourceFolderScope::Folders excludedFolders;
    SourceFolderScope::Libraries catalogExcludedFolders;
    std::string sourceFoldersParent;
    std::string sourceFoldersLibraryId;
};

int ParseCommandLine(int argc, const char* const argv[], CommandLineOptions& options);
