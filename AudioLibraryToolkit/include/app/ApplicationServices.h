#pragma once

#include "CommandLine.h"
#include "JobJournal.h"

#include <filesystem>
#include <iosfwd>
#include <vector>

namespace AudioRepair { struct Plan; }
struct MediaDirectoryElement;

namespace ApplicationServices
{
int Run(const CommandLineOptions& options);
// Persistent jobs (F-014) for the interactive menu.
std::string DescribeJob(const Jobs::JobRecord& record);
std::string NextJobStep(const Jobs::JobRecord& record);
// New job binding for an executed menu convert/repair request, replayable by "resume".
// Uses the loaded default configuration; an empty id means journaling is unavailable.
Jobs::JobBinding NewJob(const CommandLineOptions& options, const std::filesystem::path& outputRoot);
}

namespace ApplicationServiceOperations
{
int Scan(const std::filesystem::path& input, const std::filesystem::path& outputRoot,
    bool archiveFlacMetadata, bool fullRescan, const Jobs::JobBinding& job = {},
    const std::string& outputName = {});
int FindDuplicates(const std::filesystem::path& jsonDirectory, bool openFolders,
    const std::filesystem::path& reportPath,
    const std::vector<std::filesystem::path>& quarantinePaths,
    const std::filesystem::path& outputRoot, const std::vector<MediaDirectoryElement>& libraries,
    bool moveSources = false);
int FindDuplicates(const std::vector<std::filesystem::path>& jsonDirectories, bool openFolders,
    const std::filesystem::path& reportPath,
    const std::vector<std::filesystem::path>& quarantinePaths,
    const std::filesystem::path& outputRoot, const std::vector<MediaDirectoryElement>& libraries,
    bool moveSources = false);
int ListCatalogs(const std::filesystem::path& outputRoot,
    const std::vector<MediaDirectoryElement>& libraries, std::ostream& output);
// Deletes an orphan catalog folder (generated files only) and writes one JSON result record.
int RemoveCatalog(const std::filesystem::path& outputRoot,
    const std::vector<MediaDirectoryElement>& libraries, const std::filesystem::path& catalogPath,
    std::ostream& output);
int ImportDatabase(const std::filesystem::path& jsonDirectory,
    const std::filesystem::path& outputRoot);
void PrintRepairFindings(const AudioRepair::Plan& plan);
bool ValidateRepairOutput(const std::filesystem::path& output,
    const std::vector<MediaDirectoryElement>& libraries);
}
