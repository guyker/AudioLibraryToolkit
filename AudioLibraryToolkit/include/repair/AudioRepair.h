#pragma once

#include "SourceFolderScope.h"
#include "JobJournal.h"
#include "RepairRules.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Plans and executes selected repairs into a separate output tree; sources are never modified.
namespace AudioRepair
{
struct Finding
{
    std::filesystem::path source;
    std::string rule;
    // repairable, repaired, manual-review or unreadable.
    std::string status;
    std::size_t count{ 0 };
    std::string detail;
    std::optional<RepairIntegrity::Issue> evidence;
    std::string proofStatus;
    bool detectionOnly{};
};

struct FindingImpact
{
    enum class Risk { Low, Compatibility, Review };
    Risk risk;
    std::string_view label;
    std::string_view unchangedDetail;
    std::string_view fixDetail;
};

FindingImpact DescribeFindingImpact(const Finding& finding);

struct PlannedFile
{
    std::filesystem::path source;
    std::filesystem::path target;
    std::filesystem::path temporary;
    std::uintmax_t size{ 0 };
    std::filesystem::file_time_type modified;
    bool repair{ false };
    // Fix rule ids with their counts, re-checked against the source before writing.
    std::vector<std::pair<std::string, std::size_t>> fixes;
    std::string status{ "not-attempted" };
    std::string sourceDigest, editDigest, originalMd5;
    // SHA-256 of the source bytes that produced plan.decoded[source]; empty when that decode may not be reused.
    std::string decodedDigest;
    std::uint64_t frameSamples{}, declaredSamples{};
    RepairRules::Proof proof;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> editRanges;
    // Resume: an existing destination this job wrote but did not journal (the item active when it stopped).
    bool replace{ false };
};

struct CatalogCandidateFilter
{
    std::set<std::filesystem::path> paths;
    std::string libraryId;
    std::string runId;
    std::string databasePath;
    std::uint64_t generation{ 0 };
    std::vector<std::string> findingCodes;
};

struct Plan
{
    std::filesystem::path input;
    std::filesystem::path output;
    bool overwrite{ false };
    bool dryRun{ false };
    std::size_t workers{ 4 };
    // Empty enables every rule.
    std::set<std::string> rules;
    std::size_t inspectedFiles{ 0 };
    // Inspected audio files per folder relative to input; reports use it to tell whole-album from partial findings.
    std::map<std::filesystem::path, std::size_t> folderTracks;
    std::vector<std::filesystem::path> repairedFolders;
    std::vector<PlannedFile> files;
    std::vector<Finding> findings;
    std::vector<std::filesystem::path> conflicts;
    RepairIntegrity::Categories categories;
    std::map<std::filesystem::path, RepairPcmProof> decoded;
    // Persistent pause/resume binding (F-014); empty id disables journaling.
    Jobs::JobBinding job;
    std::unique_ptr<Jobs::JobRun> jobRun;
    std::unique_ptr<Jobs::ScopedJobActivity> jobActivity;
    bool markerPrepared{ false };
    std::optional<CatalogCandidateFilter> catalogCandidateFilter;
    SourceFolderScope::Folders selectedPaths;
    std::vector<std::filesystem::path> skippedSuspects;
    // Files verified as installed by an earlier session of the job (status "installed" before Execute).
    std::size_t resumedFiles{ 0 };
};

// Execute result when a pause request stopped the run at a batch/album boundary (the job is resumable).
inline constexpr int PausedResult = 2;

int Prepare(const std::filesystem::path& input, const std::filesystem::path& output,
    bool overwrite, const std::set<std::string>& rules, Plan& plan,
    std::size_t workers = 4, bool dryRun = false, const RepairIntegrity::Categories& categories = {},
    const Jobs::JobBinding& job = {},
    const std::optional<CatalogCandidateFilter>& candidateFilter = std::nullopt,
    const SourceFolderScope::Folders& excludedFolders = {},
    const SourceFolderScope::Folders& selectedPaths = {});
bool ReportDestinationConflicts(const Plan& plan);
int Execute(Plan& plan, std::size_t* repaired = nullptr, std::size_t* copied = nullptr);
int PrintDryRunReport(const Plan& plan);
bool WritePreviewReports(const std::vector<Plan>& plans);
}
