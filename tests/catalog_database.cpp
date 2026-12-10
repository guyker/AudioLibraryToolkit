#include "CatalogDatabase.h"
#include "DecodeAnalyzer.h"
#include "JobJournal.h"

#include <chrono>
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <sqlite3.h>

namespace fs = std::filesystem;

namespace
{

void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

MediaAlbum makeAlbum(const fs::path& libraryRoot, const std::string& folder,
    const std::string& title)
{
    const auto albumPath = libraryRoot / folder;
    MediaRecord record;
    record.relativePath = "01 - track.flac";
    record.sizeBytes = 1234;
    const auto file = albumPath / record.relativePath;
    if (fs::is_regular_file(file)) {
        record.sizeBytes = fs::file_size(file);
        record.modifiedUtc = CommonUtils::fileModificationTimeUtc(file);
        record.integrity.fileSha256 = DecodeAnalyzer::FileSha256(file);
    }
    record.format = "flac";
    record.tagSupport = "supported";
    record.nativeInventorySupport = "complete";
    record.chapterSupport = "supported";
    record.tags["title"] = { title };
    record.tags["album"] = { folder };
    MediaTrack track;
    track.trackPath = record.relativePath;
    track.fs_fileSize = record.sizeBytes;
    track.catalogRecord = record;
    track.libraryRoot = libraryRoot;
    return { fs::directory_entry(albumPath), { std::move(track) } };
}

MediaAlbum makeRootAlbum(const fs::path& libraryRoot)
{
    MediaRecord record;
    record.relativePath = "loose.flac";
    record.sizeBytes = 1234;
    record.format = "flac";
    record.tagSupport = "supported";
    record.nativeInventorySupport = "complete";
    record.chapterSupport = "supported";
    record.tags["title"] = { "Loose track" };
    record.tags["album"] = { "Library root" };
    MediaTrack track;
    track.trackPath = record.relativePath;
    track.fs_fileSize = record.sizeBytes;
    track.catalogRecord = record;
    track.libraryRoot = libraryRoot;
    return { fs::directory_entry(libraryRoot), { std::move(track) } };
}

CatalogLibraryOptions options(std::string uid, std::string name, const fs::path& root)
{
    return { std::move(uid), std::move(name), root, "standard", "full" };
}

void createAlbumDirectory(const fs::path& root, const std::string& folder)
{
    fs::create_directories(root / folder);
}

void import(const fs::path& database, const CatalogLibraryOptions& library,
    DirectoryContentEntryList albums, bool allowMassRemoval = false)
{
    require(CatalogDatabase::Import(albums, library, database, allowMassRemoval),
        "complete library import should succeed");
}

std::string scalarText(const fs::path& databasePath, const char* sql)
{
    sqlite3* database = nullptr;
    require(sqlite3_open_v2(databasePath.string().c_str(), &database,
        SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK, "could not open test catalog");
    sqlite3_stmt* statement = nullptr;
    const int prepared = sqlite3_prepare_v2(database, sql, -1, &statement, nullptr);
    if (prepared != SQLITE_OK) {
        const std::string error = sqlite3_errmsg(database);
        sqlite3_close(database);
        throw std::runtime_error(error);
    }
    const int result = sqlite3_step(statement);
    if (result != SQLITE_ROW) {
        const std::string error = sqlite3_errmsg(database);
        sqlite3_finalize(statement);
        sqlite3_close(database);
        throw std::runtime_error(error);
    }
    const auto* text = sqlite3_column_text(statement, 0);
    const std::string value = text == nullptr ? "" :
        reinterpret_cast<const char*>(text);
    sqlite3_finalize(statement);
    sqlite3_close(database);
    return value;
}

int scalarInt(const fs::path& databasePath, const char* sql)
{
    return std::stoi(scalarText(databasePath, sql));
}

std::vector<char> readBytes(const fs::path& path)
{
    std::ifstream input(path, std::ios::binary);
    require(input.good(), "could not read test catalog bytes");
    return { std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>() };
}

void writeSql(const fs::path& databasePath, const char* sql)
{
    sqlite3* database = nullptr;
    require(sqlite3_open(databasePath.string().c_str(), &database) == SQLITE_OK,
        "could not open writable catalog fixture");
    char* error = nullptr;
    const int result = sqlite3_exec(database, sql, nullptr, nullptr, &error);
    if (result != SQLITE_OK) {
        const std::string message = error == nullptr ? sqlite3_errmsg(database) : error;
        sqlite3_free(error);
        sqlite3_close(database);
        throw std::runtime_error(message);
    }
    sqlite3_close(database);
}

}

int main()
{
    const auto root = fs::current_path() /
        ("afc-catalog-database-test-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto libraryA = root / "sources" / "library-a";
    const auto libraryARenamed = root / "sources" / "library-a-renamed";
    const auto libraryB = root / "sources" / "library-b";
    const auto looseLibrary = root / "sources" / "loose-library";
    const auto safetyLibrary = root / "sources" / "safety-library";
    const auto missingLibrary = root / "sources" / "missing-library";
    const auto database = root / "database" / "catalog.sqlite";
    const auto safetyDatabase = root / "database" / "safety.sqlite";
    const auto replacementDatabase = root / "database" / "replacement.sqlite";
    const auto replacementParent = root / "sources" / "replacement-parent";
    const auto replacementChildA = replacementParent / "child-a";
    const auto replacementChildB = replacementParent / "child-b";
    const auto nestedReplacementParent = root / "sources" / "nested-parent";
    const auto nestedReplacementRoot = nestedReplacementParent / "new-root";
    const auto nestedReplacementDatabase = root / "database" / "nested-replacement.sqlite";
    const auto v2Database = root / "database" / "prototype-v2.sqlite";
    try {
        createAlbumDirectory(libraryA, "Album A");
        createAlbumDirectory(libraryA, "Album A2");
        createAlbumDirectory(libraryARenamed, "Album A");
        createAlbumDirectory(libraryB, "Album B");
        fs::create_directories(looseLibrary);
        std::ofstream(looseLibrary / "loose.flac", std::ios::binary).put('x');
        fs::create_directories(database.parent_path());
        const auto state = root / "job-state";
#ifdef _WIN32
        require(_wputenv_s(L"AUDIOLIBRARYTOOLKIT_STATE_DIR", state.c_str()) == 0, "could not isolate job state");
#else
        require(setenv("AUDIOLIBRARYTOOLKIT_STATE_DIR", state.c_str(), 1) == 0, "could not isolate job state");
#endif
        Jobs::JobBinding binding;
        binding.id = Jobs::NewJobId("catalog");
        binding.catalogReservation = "library-a-reservation";
        Jobs::JobRun catalogJob;
        std::string reservationError;
        Jobs::WithCatalogCopyLease({{binding.catalogReservation, libraryA}}, [&] {
            require(!catalogJob.Begin(binding, "catalog", libraryA, root / "export", 0, 0, reservationError) &&
                reservationError.find("registry is busy") != std::string::npos,
                "a catalog reservation must not start during a confirmed copy");
        });
        require(catalogJob.Begin(binding, "catalog", libraryA, root / "export", 0, 0, reservationError) &&
            catalogJob.Finished("completed"), "a catalog reservation should start after the copy lease releases");

        auto extraction = options("stable-library-a", "Library A", libraryA);
        extraction.extractionFingerprint = "reader=1;probe=100";
        std::map<std::string, MediaRecord> cache;
        require(CatalogDatabase::ReadExtractionCache(database, extraction, cache) && cache.empty() &&
                !fs::exists(database), "a first lookup should not create a database");
        const auto trackA = libraryA / "Album A" / "01 - track.flac";
        const auto trackA2 = libraryA / "Album A2" / "01 - track.flac";
        std::ofstream(trackA, std::ios::binary).put('a');
        std::ofstream(trackA2, std::ios::binary).put('b');
        import(database, extraction,
            { makeAlbum(libraryA, "Album A", "Track A"),
              makeAlbum(libraryA, "Album A2", "Track A2") });
        import(database, options("stable-library-b", "Library B", libraryB),
            { makeAlbum(libraryB, "Album B", "Track B") });
        import(database, options("stable-loose-library", "Loose Library", looseLibrary),
            { makeRootAlbum(looseLibrary) });
        require(CatalogDatabase::ReadExtractionCache(database, extraction, cache) && cache.size() == 2 &&
                cache.contains(CommonUtils::path_to_utf8(libraryA / "Album A" / "01 - track.flac")),
            "the cache should return only the selected library's committed records by source path");
        auto changedExtraction = extraction;
        changedExtraction.extractionFingerprint = "reader=1;probe=200";
        require(CatalogDatabase::ReadExtractionCache(database, changedExtraction, cache) && cache.empty(),
            "a different extraction fingerprint must invalidate committed records");
        changedExtraction = extraction;
        changedExtraction.currentRoot = libraryARenamed;
        require(CatalogDatabase::ReadExtractionCache(database, changedExtraction, cache) && cache.empty(),
            "matching extraction settings must not allow reuse at a different root");

        CatalogRemovalPreview threshold;
        threshold = { 100, 19 };
        require(!threshold.RequiresMassRemovalApproval(),
            "removal below twenty percent should not require approval");
        threshold = { 100, 20 };
        require(!threshold.RequiresMassRemovalApproval(),
            "removal at twenty percent should not require approval");
        threshold = { 100, 21 };
        require(threshold.RequiresMassRemovalApproval(),
            "removal above twenty percent should require approval");
        threshold = { 3000, 499 };
        require(!threshold.RequiresMassRemovalApproval(),
            "removal below 500 files and twenty percent should not require approval");
        threshold = { 3000, 500 };
        require(!threshold.RequiresMassRemovalApproval(),
            "removal at 500 files and below twenty percent should not require approval");
        threshold = { 3000, 501 };
        require(threshold.RequiresMassRemovalApproval(),
            "removal above 500 files should require approval");

        DirectoryContentEntryList safetyAlbums;
        for (int index = 0; index < 10; ++index) {
            const auto folder = "Album " + std::to_string(index);
            createAlbumDirectory(safetyLibrary, folder);
            safetyAlbums.push_back(makeAlbum(safetyLibrary, folder,
                "Track " + std::to_string(index)));
        }
        import(safetyDatabase, options("stable-safety-library", "Safety Library", safetyLibrary),
            safetyAlbums);
        DirectoryContentEntryList exactlyTwentyPercent(
            safetyAlbums.begin(), safetyAlbums.begin() + 8);
        CatalogRemovalPreview safetyPreview;
        require(CatalogDatabase::PreviewReconciliation(exactlyTwentyPercent,
                options("stable-safety-library", "Safety Library", safetyLibrary),
                safetyDatabase, safetyPreview) &&
                safetyPreview.presentFiles == 10 && safetyPreview.filesToRemove == 2 &&
                !safetyPreview.RequiresMassRemovalApproval(),
            "a 20% removal preview should be allowed without extra authorization");
        auto publication = options("stable-safety-library", "Safety Library", safetyLibrary);
        publication.expectedGeneration = safetyPreview.generation;
        publication.publicationId = "catalog-regression-publication";
        import(safetyDatabase, publication, exactlyTwentyPercent);
        import(safetyDatabase, publication, exactlyTwentyPercent);
        require(scalarInt(safetyDatabase, "SELECT generation FROM libraries;") == 2 &&
                scalarInt(safetyDatabase, "SELECT COUNT(*) FROM catalog_runs;") == 2 &&
                scalarInt(safetyDatabase,
                    "SELECT COUNT(*) FROM catalog_runs WHERE run_id='catalog-regression-publication';") == 1,
            "replaying a committed job must not write a second run or increment the generation");

        DirectoryContentEntryList massRemoval(
            exactlyTwentyPercent.begin(), exactlyTwentyPercent.begin() + 6);
        auto staleApproval = options("stable-safety-library", "Safety Library", safetyLibrary);
        staleApproval.expectedGeneration = safetyPreview.generation;
        require(staleApproval.expectedGeneration == 1 &&
                !CatalogDatabase::Import(massRemoval, staleApproval, safetyDatabase, true),
            "mass-removal authorization must not permit publication against a newer generation");
        require(CatalogDatabase::PreviewReconciliation(massRemoval,
                options("stable-safety-library", "Safety Library", safetyLibrary),
                safetyDatabase, safetyPreview) &&
                safetyPreview.presentFiles == 8 && safetyPreview.filesToRemove == 2 &&
                safetyPreview.RequiresMassRemovalApproval(),
            "a removal above 20% should be identified before publication");
        require(!CatalogDatabase::Import(massRemoval,
                options("stable-safety-library", "Safety Library", safetyLibrary),
                safetyDatabase),
            "an unapproved mass removal must fail closed");
        require(scalarInt(safetyDatabase, "SELECT COUNT(*) FROM current_files;") == 8 &&
                scalarInt(safetyDatabase, "SELECT COUNT(*) FROM catalog_runs;") == 2 &&
                scalarInt(safetyDatabase,
                    "SELECT COUNT(*) FROM files WHERE removed_run IS NOT NULL;") == 2,
            "refused mass removal must not change current rows, history, or run records");
        import(safetyDatabase,
            options("stable-safety-library", "Safety Library", safetyLibrary),
            massRemoval, true);
        require(scalarInt(safetyDatabase, "SELECT COUNT(*) FROM current_files;") == 6 &&
                scalarInt(safetyDatabase,
                    "SELECT COUNT(*) FROM files WHERE removed_run IS NOT NULL;") == 4,
            "explicit approval should allow a guarded full-run reconciliation");
        for (int index = 4; index < 6; ++index) {
            std::ofstream(safetyLibrary / ("Album " + std::to_string(index)) / "01 - track.flac").put('x');
        }
        DirectoryContentEntryList withExclusions(massRemoval.begin(), massRemoval.begin() + 4);
        require(CatalogDatabase::PreviewReconciliation(withExclusions,
                options("stable-safety-library", "Safety Library", safetyLibrary),
                safetyDatabase, safetyPreview) && safetyPreview.filesToRemove == 0,
            "omitting files still on disk must not count as verified removal");
        import(safetyDatabase, options("stable-safety-library", "Safety Library", safetyLibrary), withExclusions);
        require(scalarInt(safetyDatabase, "SELECT COUNT(*) FROM current_files;") == 4 &&
                scalarInt(safetyDatabase, "SELECT COUNT(*) FROM files WHERE excluded_by_config=1 AND removed_run IS NULL;") == 2,
            "files omitted but still present should be retained outside current duplicate scope");
        import(safetyDatabase, options("stable-safety-library", "Safety Library", safetyLibrary), massRemoval);

        // Error policy: a track that failed extraction keeps its previous record and album, is not reconciled
        // as removed or excluded, and is recorded for review until a later run reads it.
        const auto failureLibrary = root / "sources" / "failure-library";
        const auto failureDatabase = root / "database" / "failures.sqlite";
        createAlbumDirectory(failureLibrary, "Album F");
        createAlbumDirectory(failureLibrary, "Album G");
        std::ofstream(failureLibrary / "Album F" / "01 - track.flac", std::ios::binary).put('f');
        std::ofstream(failureLibrary / "Album G" / "01 - track.flac", std::ios::binary).put('g');
        const auto failureOptions = options("stable-failure-library", "Failure Library", failureLibrary);
        import(failureDatabase, failureOptions,
            { makeAlbum(failureLibrary, "Album F", "Track F"), makeAlbum(failureLibrary, "Album G", "Track G") });
        auto withFailure = failureOptions;
        withFailure.failures.push_back({ failureLibrary / "Album G" / "01 - track.flac", failureLibrary / "Album G",
            "metadata", "metadata_read_failed", "Unreadable FLAC" });
        CatalogRemovalPreview failurePreview;
        require(CatalogDatabase::PreviewReconciliation({ makeAlbum(failureLibrary, "Album F", "Track F") },
                withFailure, failureDatabase, failurePreview) && failurePreview.filesToRemove == 0,
            "a failed track must not be previewed as removed");
        import(failureDatabase, withFailure, { makeAlbum(failureLibrary, "Album F", "Track F") });
        import(failureDatabase, withFailure, { makeAlbum(failureLibrary, "Album F", "Track F") });
        require(scalarInt(failureDatabase, "SELECT COUNT(*) FROM current_files;") == 2 &&
                scalarInt(failureDatabase, "SELECT COUNT(*) FROM current_albums;") == 2 &&
                scalarInt(failureDatabase, "SELECT COUNT(*) FROM catalog_failures;") == 1 &&
                scalarInt(failureDatabase, "SELECT attempts FROM catalog_failures;") == 2,
            "a failed track should keep its previous record and album and count repeated failures");
        std::vector<CatalogFailureInfo> recordedFailures;
        require(CatalogDatabase::ReadFailures(failureDatabase, {}, recordedFailures, "auto") &&
                recordedFailures.size() == 1 && recordedFailures[0].relativePath == "Album G/01 - track.flac" &&
                recordedFailures[0].albumRelativePath == "Album G" && recordedFailures[0].hasPreviousRecord &&
                recordedFailures[0].code == "metadata_read_failed" &&
                CatalogDatabase::Validate(failureDatabase, "auto"),
            "recorded failures should be readable and keep the catalog valid");
        require(CatalogDatabase::ReadFailures(failureDatabase, { "other-library" }, recordedFailures, "auto") &&
                recordedFailures.empty(), "failures should be filtered by library ID");
        auto conflicting = withFailure;
        conflicting.failures[0].path = failureLibrary / "Album F" / "01 - track.flac";
        conflicting.failures[0].album = failureLibrary / "Album F";
        require(!CatalogDatabase::Import({ makeAlbum(failureLibrary, "Album F", "Track F") }, conflicting,
                failureDatabase, false), "a track cannot be both published and recorded as failed");
        import(failureDatabase, failureOptions,
            { makeAlbum(failureLibrary, "Album F", "Track F"), makeAlbum(failureLibrary, "Album G", "Track G") });
        require(CatalogDatabase::ReadFailures(failureDatabase, {}, recordedFailures, "auto") &&
                recordedFailures.empty(), "a successful read should clear the recorded failure");

        createAlbumDirectory(replacementChildA, "Album A");
        createAlbumDirectory(replacementChildB, "Album B");
        const auto replacementTrackA = replacementChildA / "Album A" / "01 - track.flac";
        const auto replacementTrackB = replacementChildB / "Album B" / "01 - track.flac";
        std::ofstream(replacementTrackA, std::ios::binary).put('a');
        std::ofstream(replacementTrackB, std::ios::binary).put('b');
        import(replacementDatabase, options("replacement-child-a", "Child A", replacementChildA),
            { makeAlbum(replacementChildA, "Album A", "Track A") });
        import(replacementDatabase, options("replacement-child-b", "Child B", replacementChildB),
            { makeAlbum(replacementChildB, "Album B", "Track B") });
        const auto sourceBytesA = readBytes(replacementTrackA);
        const auto sourceBytesB = readBytes(replacementTrackB);
        std::vector<CatalogLibraryInfo> replacementInventory;
        require(CatalogDatabase::ListLibraries(replacementDatabase, replacementInventory) &&
                replacementInventory.size() == 2,
            "replacement fixture should contain two independently saved child collections");
        const auto approvedA = std::ranges::find(replacementInventory, "replacement-child-a",
            &CatalogLibraryInfo::libraryUid);
        const auto approvedB = std::ranges::find(replacementInventory, "replacement-child-b",
            &CatalogLibraryInfo::libraryUid);
        require(approvedA != replacementInventory.end() && approvedB != replacementInventory.end(),
            "replacement fixture should expose both saved collection generations");
        auto replacement = options("replacement-parent", "Replacement Parent", replacementParent);
        replacement.replacementCatalogs = {
            { approvedA->libraryUid, approvedA->generation },
            { approvedB->libraryUid, approvedB->generation }
        };
        replacement.replacementBackupPath = root / "database" / "replacement-before.sqlite";
        replacement.expectedGeneration = 0;
        replacement.publicationId = "replacement-parent-publication";
        replacement.scope = "partial";
        replacement.excludedFolders.push_back("child-b");
        const DirectoryContentEntryList replacementAlbums{
            makeAlbum(replacementParent, "child-a/Album A", "Replaced A")
        };
        auto invalidScopedAlbums = replacementAlbums;
        invalidScopedAlbums.push_back(makeAlbum(replacementParent, "child-b/Album B", "Excluded"));
        require(!CatalogDatabase::Import(invalidScopedAlbums, replacement, replacementDatabase) &&
                scalarInt(replacementDatabase, "SELECT COUNT(*) FROM current_files;") == 2,
            "replacement must reject records from excluded folders without changing saved catalogs");
        require(!CatalogDatabase::Import(replacementAlbums,
                options("unapproved-parent", "Unapproved Parent", replacementParent), replacementDatabase),
            "overlapping saved collections must remain protected without explicit replacement approval");
        auto staleReplacement = replacement;
        ++staleReplacement.replacementCatalogs.front().generation;
        require(!CatalogDatabase::Import(replacementAlbums, staleReplacement, replacementDatabase) &&
                scalarInt(replacementDatabase, "SELECT COUNT(*) FROM libraries;") == 2,
            "a stale approved generation must refuse replacement without changing saved collections");
        auto incompleteApproval = replacement;
        incompleteApproval.replacementCatalogs.pop_back();
        require(!CatalogDatabase::Import(replacementAlbums, incompleteApproval, replacementDatabase) &&
                scalarInt(replacementDatabase, "SELECT COUNT(*) FROM libraries;") == 2,
            "an approval omitting one overlapping collection must refuse the entire replacement");

        writeSql(replacementDatabase, R"sql(
CREATE TRIGGER reject_test_replacement BEFORE INSERT ON libraries
WHEN NEW.library_uid='replacement-parent'
BEGIN SELECT RAISE(ABORT,'test replacement failure'); END;
)sql");
        require(!CatalogDatabase::Import(replacementAlbums, replacement, replacementDatabase) &&
                scalarInt(replacementDatabase, "SELECT COUNT(*) FROM libraries;") == 2 &&
                scalarInt(replacementDatabase, "SELECT COUNT(*) FROM current_files;") == 2,
            "a failure after deleting approved collections must roll the entire replacement back");
        require(fs::exists(replacement.replacementBackupPath) &&
                CatalogDatabase::Validate(replacement.replacementBackupPath, "auto"),
            "the safety backup must be created and validated before replacement publication");
        writeSql(replacementDatabase, "DROP TRIGGER reject_test_replacement;");
        require(CatalogDatabase::Import(replacementAlbums, replacement, replacementDatabase) &&
                scalarInt(replacementDatabase, "SELECT COUNT(*) FROM libraries;") == 1 &&
                scalarInt(replacementDatabase, "SELECT COUNT(*) FROM current_files;") == 1 &&
                scalarInt(replacementDatabase, "SELECT COUNT(*) FROM current_albums;") == 1 &&
                scalarText(replacementDatabase, "SELECT library_uid FROM libraries;") == "replacement-parent" &&
                scalarText(replacementDatabase, "SELECT scope_kind FROM catalog_runs;") == "partial",
            "a scoped replacement must publish only included albums and remove both saved child collections");
        require(readBytes(replacementTrackA) == sourceBytesA && readBytes(replacementTrackB) == sourceBytesB,
            "replacement must leave every source file byte-for-byte unchanged");
        const auto savedReplacementBackup = root / "database" / "replacement-before-retained.sqlite";
        fs::rename(replacement.replacementBackupPath, savedReplacementBackup);
        const auto committedReplacementBytes = readBytes(replacementDatabase);
        require(!CatalogDatabase::Import(replacementAlbums, replacement, replacementDatabase) &&
                !fs::exists(replacement.replacementBackupPath) &&
                readBytes(replacementDatabase) == committedReplacementBytes &&
                scalarInt(replacementDatabase, "SELECT generation FROM libraries;") == 1,
            "committed replay must not recreate a lost recovery backup from the post-replacement catalog");
        require(CatalogDatabase::Backup(replacementDatabase, replacement.replacementBackupPath, "auto"),
            "the wrong recovery backup fixture should be a valid post-replacement catalog");
        require(!CatalogDatabase::Import(replacementAlbums, replacement, replacementDatabase),
            "committed replay must reject a backup that lacks the approved old catalog generations");
        fs::remove(replacement.replacementBackupPath);
        fs::rename(savedReplacementBackup, replacement.replacementBackupPath);
        CatalogImportResult replacementReplay;
        require(CatalogDatabase::Import(
                replacementAlbums, replacement, replacementDatabase, false, &replacementReplay),
            "replaying a committed replacement should succeed");
        require(replacementReplay.replayed,
            "replaying a committed replacement should report replay without mutation");
        require(scalarInt(replacementDatabase, "SELECT COUNT(*) FROM libraries;") == 1 &&
                scalarInt(replacementDatabase, "SELECT COUNT(*) FROM current_files;") == 1,
            "replaying a committed replacement must succeed after its approved collections have been deleted");
        auto changedScopeReplay = replacement;
        changedScopeReplay.excludedFolders.push_back("other");
        require(!CatalogDatabase::Import(replacementAlbums, changedScopeReplay, replacementDatabase),
            "a scoped replacement replay must reject changed folder exclusions");
        DirectoryContentEntryList backedUpChildren;
        require(CatalogDatabase::ReadAlbums(replacement.replacementBackupPath,
                    { "replacement-child-a", "replacement-child-b" }, backedUpChildren) &&
                backedUpChildren.size() == 2,
            "the validated backup must preserve the replaced collections");
        import(replacementDatabase, options("replacement-parent", "Replacement Parent", replacementParent),
            { makeAlbum(replacementParent, "child-a/Album A", "Normal rescan") });
        require(scalarInt(replacementDatabase, "SELECT generation FROM libraries;") == 2,
            "ordinary catalog rescans must continue to work after replacement");

        createAlbumDirectory(nestedReplacementParent, "old-album");
        createAlbumDirectory(nestedReplacementRoot, "new-album");
        const auto nestedOldTrack = nestedReplacementParent / "old-album" / "01 - track.flac";
        const auto nestedNewTrack = nestedReplacementRoot / "new-album" / "01 - track.flac";
        std::ofstream(nestedOldTrack, std::ios::binary).put('o');
        std::ofstream(nestedNewTrack, std::ios::binary).put('n');
        import(nestedReplacementDatabase, options("nested-old-parent", "Old Parent", nestedReplacementParent),
            { makeAlbum(nestedReplacementParent, "old-album", "Old") });
        auto scopedParent = options("nested-old-parent", "Old Parent", nestedReplacementParent);
        scopedParent.scope = "partial";
        scopedParent.excludedFolders.push_back("new-root");
        import(nestedReplacementDatabase, scopedParent,
            { makeAlbum(nestedReplacementParent, "old-album", "Old") });
        require(scalarInt(nestedReplacementDatabase, "PRAGMA user_version;") == 4 &&
                CatalogDatabase::Validate(nestedReplacementDatabase, "auto"),
            "a catalog upgraded by a scoped scan must pass full validation");
        const auto nestedOldBytes = readBytes(nestedOldTrack);
        std::vector<CatalogLibraryInfo> nestedInventory;
        require(CatalogDatabase::ListLibraries(nestedReplacementDatabase, nestedInventory) &&
                nestedInventory.size() == 1,
            "nested replacement fixture should contain the saved parent collection");
        auto nestedReplacement = options("nested-new-root", "Nested Root", nestedReplacementRoot);
        nestedReplacement.replacementCatalogs = {
            { nestedInventory.front().libraryUid, nestedInventory.front().generation }
        };
        nestedReplacement.replacementBackupPath = root / "database" / "nested-before.sqlite";
        writeSql(nestedReplacementDatabase, R"sql(
CREATE TRIGGER reject_nested_replacement BEFORE INSERT ON libraries
WHEN NEW.library_uid='nested-new-root'
BEGIN SELECT RAISE(ABORT,'test nested replacement failure'); END;
)sql");
        require(!CatalogDatabase::Import(
                { makeAlbum(nestedReplacementRoot, "new-album", "New") },
                nestedReplacement, nestedReplacementDatabase) &&
                CatalogDatabase::Validate(nestedReplacement.replacementBackupPath, "auto") &&
                scalarInt(nestedReplacementDatabase, "SELECT COUNT(*) FROM current_files;") == 1,
            "a failed nested replacement must leave a valid v4 backup and retain the old catalog");
        writeSql(nestedReplacementDatabase, "DROP TRIGGER reject_nested_replacement;");
        require(CatalogDatabase::Import(
                { makeAlbum(nestedReplacementRoot, "new-album", "New") },
                nestedReplacement, nestedReplacementDatabase) &&
                scalarInt(nestedReplacementDatabase, "SELECT COUNT(*) FROM libraries;") == 1 &&
                scalarInt(nestedReplacementDatabase, "SELECT COUNT(*) FROM current_files;") == 1,
            "retrying a nested replacement must reuse its valid backup and publish the nested root");
        require(readBytes(nestedOldTrack) == nestedOldBytes &&
                readBytes(nestedNewTrack) == std::vector<char>{ 'n' },
            "nested replacement must not modify the old or new source files");
        require(CatalogDatabase::Validate(nestedReplacement.replacementBackupPath, "auto") &&
                scalarInt(nestedReplacement.replacementBackupPath, "PRAGMA user_version;") == 4 &&
                scalarInt(nestedReplacement.replacementBackupPath, "SELECT COUNT(*) FROM current_files;") == 1,
            "nested replacement must retain a valid v4 backup of the old catalog");

        CatalogLibraryOptions missingRootOptions{
            "stable-safety-library", "Safety Library", missingLibrary, "standard", "full"
        };
        require(!CatalogDatabase::PreviewReconciliation(massRemoval, missingRootOptions,
                safetyDatabase, safetyPreview) &&
                !CatalogDatabase::Import(massRemoval, missingRootOptions, safetyDatabase, true) &&
                scalarInt(safetyDatabase, "SELECT COUNT(*) FROM current_files;") == 6,
            "an unreachable source root must refuse preview and publication without mutation");

        require(scalarInt(database, "PRAGMA user_version;") == 3,
            "new shared catalogs should use schema version 3");

        std::vector<CatalogLibraryInfo> listedLibraries;
        require(CatalogDatabase::ListLibraries(database, listedLibraries),
            "shared catalog inventory should be readable");
        require(listedLibraries.size() == 3 &&
                listedLibraries[0].libraryUid == "stable-library-a" &&
                listedLibraries[0].name == "Library A" &&
                !listedLibraries[0].latestFullRunId.empty() &&
                listedLibraries[0].latestFullRunStatus == "committed" &&
                listedLibraries[0].albumCount == 2 && listedLibraries[0].fileCount == 2,
            "library inventory should expose committed run identity and counts");

        const auto olderViewDatabase = database.parent_path() / "older-inventory-view.sqlite";
        require(CatalogDatabase::Backup(database, olderViewDatabase, "auto"),
            "the older inventory view fixture should retain the committed catalog");
        writeSql(olderViewDatabase, R"sql(
DROP VIEW library_status;
CREATE VIEW library_status AS
 SELECT l.library_uid,l.name,l.current_root,l.profile,l.scope_kind,l.lifecycle_state,l.generation,
        r.status AS latest_full_run_status,r.committed_utc AS latest_full_run_utc,
        r.album_count,r.file_count
 FROM libraries l
 LEFT JOIN catalog_runs r ON r.run_id=(
   SELECT run_id FROM catalog_runs WHERE library_id=l.id AND scope_kind='full'
   ORDER BY started_utc DESC,run_id DESC LIMIT 1
 );
)sql");
        const auto olderViewBytes = readBytes(olderViewDatabase);
        std::vector<CatalogLibraryInfo> olderViewLibraries;
        require(CatalogDatabase::ListLibraries(olderViewDatabase, olderViewLibraries) &&
                olderViewLibraries.size() == listedLibraries.size(),
            "inventory must support an existing v3 view without a projected run ID");
        for (std::size_t index = 0; index < listedLibraries.size(); ++index) {
            const auto& expected = listedLibraries[index];
            const auto& actual = olderViewLibraries[index];
            require(actual.libraryUid == expected.libraryUid &&
                    actual.generation == expected.generation &&
                    actual.latestFullRunId == expected.latestFullRunId &&
                    actual.latestFullRunStatus == expected.latestFullRunStatus &&
                    actual.latestFullRunUtc == expected.latestFullRunUtc &&
                    actual.albumCount == expected.albumCount && actual.fileCount == expected.fileCount,
                "older views must retain the exact full-run identity, generation and counts");
        }
        require(readBytes(olderViewDatabase) == olderViewBytes,
            "reading an older inventory view must not migrate or rewrite the catalog");
        require(CatalogDatabase::Validate(olderViewDatabase, "auto"),
            "validation should accept the compatible older v3 inventory view projection");
        const auto olderViewBackup = database.parent_path() / "older-inventory-view-backup.sqlite";
        require(CatalogDatabase::Backup(olderViewDatabase, olderViewBackup, "auto"),
            "backup should work for a v3 catalog with the compatible older inventory view");

        DirectoryContentEntryList all;
        require(CatalogDatabase::ReadAlbums(database, {}, all),
            "shared catalog should be readable");
        require(all.size() == 4, "one database should retain albums from every library");
        DirectoryContentEntryList looseAlbums;
        require(CatalogDatabase::ReadAlbums(database, { "stable-loose-library" }, looseAlbums) &&
                looseAlbums.size() == 1,
            "a library-root audio collection should retain its root album");
        require(fs::weakly_canonical(looseAlbums.front().path.path()) ==
                fs::weakly_canonical(looseLibrary),
            "a library-root audio collection should restore the root album path");
        require(looseAlbums.front().trackList.size() == 1,
            "a library-root audio collection should restore its track");
        require(looseAlbums.front().trackList.front().trackPath == fs::path("loose.flac"),
            "a library-root audio collection should retain its relative track path");

        DirectoryContentEntryList onlyA;
        require(CatalogDatabase::ReadAlbums(database, { "stable-library-a" }, onlyA),
            "a selected stable library UID should be readable");
        require(onlyA.size() == 2, "UID filtering should exclude other libraries");
        require(std::ranges::all_of(onlyA, [](const MediaAlbum& album) {
            return album.catalogLibraryId == "stable-library-a" &&
                !album.catalogRelativePath.empty() && !album.catalogRelativePath.is_absolute();
        }), "loaded albums should retain their committed library ID and relative path");

        const auto renamedOptions = options("stable-library-a", "Renamed Library A", libraryARenamed);
        const DirectoryContentEntryList renamedAlbums{ makeAlbum(libraryARenamed, "Album A", "Track A updated") };
        require(!CatalogDatabase::Import(renamedAlbums, renamedOptions, database, true),
            "a normal publication must not silently change a library root");
        std::vector<CatalogLibraryInfo> inventory;
        require(CatalogDatabase::ListLibraries(database, inventory), "catalog inventory must be readable");
        const auto library = inventory.front();
        require(library.libraryUid == "stable-library-a", "must select the intended test library");
        require(CatalogDatabase::ReadAlbums(database, { library.libraryUid }, onlyA, "auto", std::span(&library, 1)),
            "a selected library snapshot should be readable before its generation changes");
        const char* fileKeys =
            "SELECT group_concat(id,',') FROM (SELECT f.id FROM files f JOIN libraries l ON l.id=f.library_id"
            " WHERE l.library_uid='stable-library-a' ORDER BY f.id);";
        const auto originalFileKeys = scalarText(database, fileKeys);
        require(!CatalogDatabase::RelinkLibrary(database, library, libraryB, "auto"),
            "a library cannot be relinked onto another registered root");
        const auto renamedTrack = libraryARenamed / "Album A" / trackA.filename();
        const auto renamedTrack2 = libraryARenamed / "Album A2" / trackA2.filename();
        fs::create_directories(renamedTrack2.parent_path());
        std::ofstream(renamedTrack, std::ios::binary).put('z');
        fs::copy_file(trackA2, renamedTrack2);
        fs::last_write_time(renamedTrack, fs::last_write_time(trackA));
        fs::last_write_time(renamedTrack2, fs::last_write_time(trackA2));
        require(!CatalogDatabase::RelinkLibrary(database, library, libraryARenamed, "auto"),
            "a same-size and same-mtime file with a conflicting hash must block relink");
        require(scalarInt(database, "SELECT COUNT(*) FROM library_roots WHERE library_id="
            "(SELECT id FROM libraries WHERE library_uid='stable-library-a');") == 1,
            "failed relink must not change root history");
        fs::copy_file(trackA, renamedTrack, fs::copy_options::overwrite_existing);
        fs::last_write_time(renamedTrack, fs::last_write_time(trackA));
        require(CatalogDatabase::RelinkLibrary(database, library, libraryARenamed, "auto"),
            "matching evidence must allow an explicit relink");
        require(!CatalogDatabase::ReadAlbums(database, { library.libraryUid }, onlyA, "auto", std::span(&library, 1)) &&
                onlyA.size() == 2 && onlyA.front().path.path().parent_path() == libraryA,
            "a stale root and generation must not publish albums from the newer snapshot to the caller");
        DirectoryContentEntryList relinked;
        require(CatalogDatabase::ReadAlbums(database, { library.libraryUid }, relinked) &&
                relinked.size() == 2 && relinked.front().path.path().parent_path() == libraryARenamed &&
                scalarText(database, fileKeys) == originalFileKeys,
            "relink must immediately rebase album reads without changing file identities");
        require(!CatalogDatabase::RelinkLibrary(database, library, libraryA, "auto"),
            "a stale catalog selection must not relink a newer generation");
        fs::remove(renamedTrack2);
        import(database, renamedOptions,
            { makeAlbum(libraryARenamed, "Album A", "Track A updated") }, true);
        DirectoryContentEntryList reconciled;
        require(CatalogDatabase::ReadAlbums(database, { "stable-library-a" }, reconciled),
            "updated library UID should remain readable");
        require(reconciled.size() == 1, "full reconciliation should hide albums absent from the complete input");
        require(reconciled.front().trackList.front().catalogRecord->tags.at("title").front() ==
            "Track A updated", "updated records should be published for the stable UID");
        require(reconciled.front().path.path() == libraryARenamed / "Album A",
            "a root rename should return album paths rooted at the new location");
        require(scalarInt(database,
            "SELECT COUNT(*) FROM files WHERE removed_run IS NOT NULL AND removed_reason='not_found';") == 1,
            "full reconciliation should soft-remove positively absent files");
        require(scalarInt(database,
            "SELECT COUNT(*) FROM library_roots WHERE library_id=(SELECT id FROM libraries WHERE library_uid='stable-library-a');") == 2,
            "the stable UID should retain root history after a root rename");
        require(scalarText(database,
            "SELECT name FROM libraries WHERE library_uid='stable-library-a';") == "Renamed Library A",
            "library metadata should update without changing its stable UID");

        DirectoryContentEntryList beforeRollback;
        require(CatalogDatabase::ReadAlbums(database, {}, beforeRollback) &&
            beforeRollback.size() == 3, "current-state reads should include all committed libraries");
        DirectoryContentEntryList invalidLater{
            makeAlbum(libraryARenamed, "Album C", "Track C"),
            makeAlbum(libraryARenamed, "../outside", "Track outside")
        };
        require(!CatalogDatabase::Import(invalidLater,
            options("stable-library-a", "Renamed Library A", libraryARenamed), database),
            "an invalid later album should fail the full-library transaction");
        DirectoryContentEntryList afterRollback;
        require(CatalogDatabase::ReadAlbums(database, {}, afterRollback) &&
            afterRollback.size() == 3, "failed imports must not publish earlier albums or removals");
        require(scalarInt(database,
            "SELECT COUNT(*) FROM albums WHERE relative_path='Album C';") == 0,
            "rollback should remove an earlier album written by the failed transaction");

        require(CatalogDatabase::Validate(database, "auto"), "a healthy committed catalog must validate");
        const auto backup = database.parent_path() / "verified-backup.sqlite";
        require(CatalogDatabase::Backup(database, backup, "auto"), "the catalog should have a standalone backup");
        writeSql(backup, "UPDATE files SET last_seen_run='no-such-run' WHERE id=(SELECT MIN(id) FROM files);");
        const auto invalidRunBytes = readBytes(backup);
        require(!CatalogDatabase::Validate(backup, "auto") && readBytes(backup) == invalidRunBytes,
            "validation must detect dangling same-library run references without writing");
        const auto docsBackup = database.parent_path() / "docs-backup.sqlite";
        require(CatalogDatabase::Backup(database, docsBackup, "auto"), "a second snapshot should be independent");
        writeSql(docsBackup, "DELETE FROM enum_docs WHERE domain=(SELECT MIN(domain) FROM enum_docs);");
        require(!CatalogDatabase::Validate(docsBackup, "auto"), "validation must reject missing enum documentation");
        const auto nested = libraryARenamed / "Album A";
        require(!CatalogDatabase::Import({}, options("overlapping-library", "Nested", nested), database) &&
                scalarInt(database, "SELECT COUNT(*) FROM libraries WHERE library_uid='overlapping-library';") == 0,
            "a different stable ID must not register a nested source");
        writeSql(database, "PRAGMA foreign_keys=OFF; UPDATE tags SET file_id=-1 WHERE file_id=(SELECT MIN(file_id) FROM tags);");
        const auto beforeInvalidCheck = readBytes(database);
        require(!CatalogDatabase::Validate(database, "auto") && readBytes(database) == beforeInvalidCheck &&
                scalarInt(database, "SELECT COUNT(*) FROM tags WHERE file_id=-1;") > 0,
            "validation must reject orphan tags without rewriting the catalog");
        writeSql(v2Database,
            "CREATE TABLE prototype_marker(value TEXT);"
            "INSERT INTO prototype_marker VALUES('untouched');"
            "PRAGMA user_version=2;");
        const auto v2BytesBefore = readBytes(v2Database);
        require(!CatalogDatabase::Import({ makeAlbum(libraryB, "Album B", "Track B") },
            options("stable-library-b", "Library B", libraryB), v2Database),
            "schema-v2 catalogs should be refused without migration");
        require(readBytes(v2Database) == v2BytesBefore &&
            scalarInt(v2Database, "PRAGMA user_version;") == 2 &&
            scalarText(v2Database, "SELECT value FROM prototype_marker;") == "untouched",
            "refusing v2 must not mutate its version or contents");

        std::error_code ignored;
        fs::remove_all(root, ignored);
        std::cout << "Catalog database regression tests passed.\n";
        return 0;
    }
    catch (const std::exception& error) {
        std::error_code ignored;
        fs::remove_all(root, ignored);
        std::cerr << error.what() << '\n';
        return 1;
    }
}
