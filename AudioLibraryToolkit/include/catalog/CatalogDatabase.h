#pragma once

#include "MediaAlbum.h"

#include <filesystem>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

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

class CatalogDatabase
{
public:
    static bool Import(const DirectoryContentEntryList& albums,
        const CatalogLibraryOptions& library,
        const std::filesystem::path& databasePath,
        bool allowMassRemoval = false);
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
        std::span<const CatalogLibraryInfo> expected = {});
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
};
