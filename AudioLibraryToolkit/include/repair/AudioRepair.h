#pragma once
#include "RepairRules.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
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
};

int Prepare(const std::filesystem::path& input, const std::filesystem::path& output,
    bool overwrite, const std::set<std::string>& rules, Plan& plan,
    std::size_t workers = 4, bool dryRun = false, const RepairIntegrity::Categories& categories = {});
bool ReportDestinationConflicts(const Plan& plan);
int Execute(Plan& plan, std::size_t* repaired = nullptr, std::size_t* copied = nullptr);
int PrintDryRunReport(const Plan& plan);
bool WritePreviewReports(const std::vector<Plan>& plans);
}
