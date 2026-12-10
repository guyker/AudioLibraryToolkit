#pragma once

#include "MediaAlbum.h"
#include "SourceFolderScope.h"

#include <filesystem>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

struct CatalogReplacementApproval
{
    std::string libraryUid;
    std::uint64_t generation{ 0 };
};

// A source track that could not be extracted in a catalog run published under the continue error policy.
// Its previous committed record (if any) stays current; the failure is kept for review and retry.
struct CatalogFileFailure
{
    std::filesystem::path path; // Absolute source track path inside the library root.
    std::filesystem::path album; // Absolute album directory; the track's parent when empty.
    std::string stage;
    std::string code;
    std::string message;
};

// One recorded failure as read back from the catalog.
struct CatalogFailureInfo
{
    std::string libraryUid;
    std::string libraryName;
    std::string relativePath;     // '/' separated, relative to the library's current root.
    std::string albumRelativePath; // '.' for the library root.
    std::string stage;
    std::string code;
    std::string message;
    std::string runId;            // Latest run that recorded the failure.
    std::string firstFailedUtc;
    std::string lastFailedUtc;
    std::uint64_t attempts{ 0 };
    bool hasPreviousRecord{ false }; // A previously committed record of the file is still current.
};

struct CatalogLibraryOptions
{
    std::string libraryUid;
    std::string name;
    std::filesystem::path currentRoot;
    std::string profile{ "standard" };
    std::string scope{ "full" };
    std::string storageKind{ "auto" };
    std::string extractionFingerprint;
    std::optional<std::uint64_t> expectedGeneration; // Zero means not yet registered.
    std::string publicationId;
    SourceFolderScope::Folders excludedFolders;
    std::vector<CatalogReplacementApproval> replacementCatalogs;
    std::filesystem::path replacementBackupPath;
    // Tracks that failed under the continue error policy. They are omitted from the snapshot without being
    // reconciled as removed or excluded, and replace this library's recorded failures in the publication scope.
    std::vector<CatalogFileFailure> failures;
};

struct CatalogLibraryInfo
{
    std::string libraryUid;
    std::string name;
    std::filesystem::path currentRoot;
    std::string profile;
    std::string scope;
    std::string lifecycleState;
    std::string latestFullRunId;
    std::string latestFullRunStatus;
    std::string latestFullRunUtc;
    std::uint64_t albumCount{ 0 };
    std::uint64_t fileCount{ 0 };
    std::uint64_t generation{ 0 };
    std::string latestRunId;
    std::string latestRunScope;
    std::string latestRunUtc;
    std::string latestRunProfile;
};

struct CatalogRemovalPreview
{
    std::uint64_t presentFiles{ 0 };
    std::uint64_t filesToRemove{ 0 };
    std::uint64_t generation{ 0 };

    bool RequiresMassRemovalApproval() const noexcept
    {
        return filesToRemove > presentFiles / 5 || filesToRemove > 500;
    }
};

struct CatalogDatabaseInfo
{
    bool exists{ true };
    std::uintmax_t fileBytes{ 0 };
    std::uintmax_t walBytes{ 0 };
    std::int64_t pageSize{ 0 };
    std::int64_t pageCount{ 0 };
    std::int64_t freelistCount{ 0 };
    std::string journalMode;
    std::string schemaVersion;
    std::string createdUtc;
    std::string sqliteVersion;
    std::uint64_t activeLibraries{ 0 };
    std::uint64_t forgottenLibraries{ 0 };
    std::uint64_t runs{ 0 };
    std::uint64_t currentAlbums{ 0 };
    std::uint64_t currentFiles{ 0 };
    std::uint64_t removedFiles{ 0 };
    std::uint64_t removedAlbums{ 0 };
};

struct CatalogStatistics
{
    std::uint64_t albums{ 0 };
    std::uint64_t files{ 0 };
    std::uint64_t totalBytes{ 0 };
    double totalDurationSeconds{ 0 };
    std::map<std::string, std::uint64_t> formats;
    std::map<std::string, std::uint64_t> sampleRates;
    std::map<std::string, std::uint64_t> bitDepths;
    std::map<std::string, std::uint64_t> channels;
    std::map<std::string, std::uint64_t> missingTags;
    std::map<std::string, std::uint64_t> findingSeverities;
    std::map<std::string, std::uint64_t> findingCodes;
};

struct CatalogCurrentFile
{
    std::string libraryUid;
    std::string relativePath; // '/' separated, relative to the library's current root.
};

struct CatalogPruneSummary
{
    std::uint64_t files{ 0 };
    std::uint64_t albums{ 0 };
    std::uint64_t runs{ 0 };
    std::uint64_t generation{ 0 }; // Generation after the prune (unchanged for a preview or no-op).
};

struct CatalogImportResult
{
    std::uint64_t filesRemoved{ 0 };
    bool replayed{ false }; // The publication had already been committed; nothing changed.
};

class CatalogDatabase
{
public:
    static bool Import(const DirectoryContentEntryList& albums,
        const CatalogLibraryOptions& library,
        const std::filesystem::path& databasePath,
        bool allowMassRemoval = false,
        CatalogImportResult* result = nullptr);
    static bool PreviewReconciliation(const DirectoryContentEntryList& albums,
        const CatalogLibraryOptions& library,
        const std::filesystem::path& databasePath,
        CatalogRemovalPreview& preview);
    static bool ListLibraries(const std::filesystem::path& databasePath,
        std::vector<CatalogLibraryInfo>& libraries,
        std::string_view storageKind = "auto");
    static bool ReadAlbums(const std::filesystem::path& databasePath,
        const std::vector<std::string>& libraryUids,
        DirectoryContentEntryList& albums,
        std::string_view storageKind = "auto",
        std::span<const CatalogLibraryInfo> expected = {},
        const SourceFolderScope::Libraries& exclusions = {});
    static bool ReadExtractionCache(const std::filesystem::path& databasePath,
        const CatalogLibraryOptions& library, std::map<std::string, MediaRecord>& records);
    static bool ForgetLibrary(const std::filesystem::path& databasePath, const CatalogLibraryInfo& library,
        std::string_view storageKind);
    static bool DeleteLibrary(const std::filesystem::path& databasePath, const CatalogLibraryInfo& library,
        std::string_view storageKind);
    static bool RelinkLibrary(const std::filesystem::path& databasePath, const CatalogLibraryInfo& library,
        const std::filesystem::path& newRoot, std::string_view storageKind);
    static bool Validate(const std::filesystem::path& databasePath, std::string_view storageKind);
    static bool VerifyCommittedRun(const std::filesystem::path& databasePath, std::string_view libraryUid,
        std::string_view runId, std::string_view storageKind);
    // The destination is a new file in a caller-owned staging directory.
    static bool Backup(const std::filesystem::path& databasePath, const std::filesystem::path& destination,
        std::string_view storageKind);
    static bool ReadDatabaseInfo(const std::filesystem::path& databasePath, CatalogDatabaseInfo& info,
        std::string_view storageKind);
    // Empty libraryUids selects every active library.
    static bool ReadStatistics(const std::filesystem::path& databasePath,
        const std::vector<std::string>& libraryUids, CatalogStatistics& statistics, std::string_view storageKind);
    static bool ReadCurrentFiles(const std::filesystem::path& databasePath, std::string_view libraryUid,
        std::vector<CatalogCurrentFile>& files, std::string_view storageKind);
    // Recorded extraction failures of the selected libraries (all when empty); none before the first such run.
    static bool ReadFailures(const std::filesystem::path& databasePath, const std::vector<std::string>& libraryUids,
        std::vector<CatalogFailureInfo>& failures, std::string_view storageKind);
    // Deletes soft-removed files/albums and runs no longer referenced (never the latest run).
    // A preview reports the same counts and rolls back.
    static bool PruneLibrary(const std::filesystem::path& databasePath, const CatalogLibraryInfo& library,
        bool preview, CatalogPruneSummary& summary, std::string_view storageKind);
    static bool Optimize(const std::filesystem::path& databasePath, std::string_view storageKind);
    // Replaces the live database with a validated copy of candidate; the caller makes the safety backup first.
    static bool RestoreFromBackup(const std::filesystem::path& databasePath, const std::filesystem::path& candidate,
        std::string_view storageKind);
};
