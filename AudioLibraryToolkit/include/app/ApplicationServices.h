#pragma once

#include "CommandLine.h"
#include "JobJournal.h"

#include <filesystem>
#include <functional>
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
int Catalog(const CommandLineOptions& options, const std::filesystem::path& outputRoot,
    const std::function<bool(Jobs::JobBinding&, const CommandLineOptions&)>& bindJob);
int FindCatalogDuplicates(const CommandLineOptions& options, const std::filesystem::path& outputRoot);
int FindCatalogTrackDuplicates(const CommandLineOptions& options);
int ListSharedCatalogs(std::ostream& output);
int ListSourceFolders(const CommandLineOptions& options);
int ForgetCatalog(const CommandLineOptions& options);
int DeleteCatalog(const CommandLineOptions& options);
int Database(const CommandLineOptions& options);
int ExportCatalogCsv(const CommandLineOptions& options, const std::filesystem::path& outputRoot);
void PrintRepairFindings(const AudioRepair::Plan& plan);
bool ValidateRepairOutput(const std::filesystem::path& output,
    const std::vector<MediaDirectoryElement>& libraries);
}
