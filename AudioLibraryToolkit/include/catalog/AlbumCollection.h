#pragma once

#include "SourceFolderScope.h"

#include <filesystem>
#include <optional>
#include <map>
#include <cstdint>


#include <iostream>

#include <future>
#include <vector>
#include <algorithm>
#include <ranges>
#include <functional>

#include "MediaInformation.h"
#include "CatalogExtractionSelection.h"

#include <forward_list>
#include <iterator>
#include <vector>
#include <list>

#include <fstream> 
#include <iostream> 

#include "CommonUtils.h"

#include "rapidjson/rapidjson.h" 
#include "rapidjson/document.h"
#include "rapidjson/istreamwrapper.h"
#include "rapidjson/writer.h"
#include "rapidjson/stringbuffer.h"
#include "rapidjson/ostreamwrapper.h"
#include "rapidjson/stringbuffer.h"


#include "rapidjson/document.h"
#include "rapidjson/writer.h"
#include "rapidjson/stringbuffer.h"
#include <set>
#include <string>
#include <string_view>
#include <filesystem>
#include "MediaAlbum.h"
#include "CatalogDatabase.h"
#include "CommonUtils.h"

enum class SortBy { AlbumName, Artist, AlbumArtist, Year, TrackCount };
namespace RunLogging { class PhaseProgress; }

struct ScanDiscoveryCounts
{
	size_t albums{ 0 };
	size_t tracks{ 0 };
	std::map<std::string, std::size_t> audioByExtension;
	std::map<std::string, std::size_t> skippedByExtension;
	struct SkippedFile
	{
		std::string relativePath;
		std::string extension;
		std::optional<std::uint64_t> sizeBytes;
		std::string reason;
	};
	std::vector<SkippedFile> skippedFiles;
	// Folders deliberately not traversed because they exceed RecursionDirectorySearchDepth.
	std::vector<std::filesystem::path> skippedDepthFolders;
};

struct CatalogWorkEstimate
{
	std::size_t reusableTracks{ 0 };
	std::size_t metadataReadTracks{ 0 };
	std::size_t decodeCandidateTracks{ 0 };
	std::uint64_t decodeInputBytes{ 0 };
};

class AlbumCollection
{
public:

	AlbumCollection() = default;
	using AlbumJsonStreamWriter = std::function<bool(std::ostream&)>;
	using AlbumJsonBatchWriter = std::function<bool(const std::filesystem::path&,
		const std::optional<std::filesystem::path>&, const std::string&, size_t, bool)>;

	// load albums from directory / Directly from media files FLAC/MP3
	// bIncludeMetadata = true - load media metadata / Calling ImportMetadata
	CommonUtils::Generator<MediaAlbumListPtr> LoadAlbumsCo(std::filesystem::path albumCollectionDirPath,
		bool bIncludeMetadata = false, size_t batchSize = 1000, ScanDiscoveryCounts* counts = nullptr,
		std::function<bool()> shouldStop = {}, bool* stoppedEarly = nullptr, bool resuming = false,
		SourceFolderScope::Folders excludedFolders = {});
	MediaAlbumListPtr LoadAlbums(std::filesystem::path albumCollectionDirPath, bool bIncludeMetadata = false);

	//Import/update Media Metadata from the current loaded Album Collection (get JSON from media files)
	//Normally this function should be called after LoadAlbums
	size_t ImportMetadata(std::shared_ptr<DirectoryContentEntryList> albumListPtr,
		size_t currentCount = 0, size_t totalCount = 0, bool bAsync = true,
		const std::map<std::string, MediaRecord>* cachedRecords = nullptr,
		RunLogging::PhaseProgress* progress = nullptr,
		const std::filesystem::path& progressRoot = {},
		const std::function<bool(const std::filesystem::path&)>& mayStart = {},
		const std::function<void(const std::filesystem::path&, const MediaRecord&)>& completed = {},
		// Called (possibly concurrently) for each track whose metadata could not be read.
		const std::function<void(const std::filesystem::path&)>& failed = {});
	CatalogWorkEstimate EstimateCatalogWork(const std::vector<MediaAlbumListPtr>& batches,
		const std::map<std::string, MediaRecord>& cachedRecords,
		const CatalogExtractionSelection& extractionSelection, bool fullRescan) const;


	//Export albums tracks information to a Database
	bool ExportToDatabase(std::shared_ptr<DirectoryContentEntryList> albumListPtr,
		const CatalogLibraryOptions& library,
		const std::filesystem::path& databasePath,
		bool allowMassRemoval = false);

	// load albums from a Json file
	std::shared_ptr<DirectoryContentEntryList> LoadAlbumsFromJSON(std::filesystem::path dirPath);
	std::shared_ptr<DirectoryContentEntryList> LoadAlbumsFromJSON(
		std::filesystem::path dirPath, std::string_view json,
		const std::function<void(size_t, size_t)>& progress = {});
	bool ReassembleAlbums(std::shared_ptr<DirectoryContentEntryList> albumListPtr);
	//Save album list and metadata to JSON file
	bool SaveAlbumsToJSON(std::shared_ptr<DirectoryContentEntryList> albumListPtr,
		const std::filesystem::path& libraryRoot,
		const AlbumJsonBatchWriter& writeAlbum,
		std::uint64_t byteLimit, const std::string& fragmentSet,
		std::vector<ScanDiagnostic>* diagnostics = nullptr,
		const std::function<bool(const std::filesystem::path&,
			const AlbumJsonStreamWriter&, size_t)>& writeAlbumStream = {});



	//compare
//	void SortAlbums(std::shared_ptr<std::vector<MediaAlbum>>, bool ascending = true);
	void SortAlbums(std::shared_ptr<DirectoryContentEntryList> albumListPtr, const std::vector<std::pair<SortBy, bool>>& criteria);

	
private:


	//private Helpers
	std::pair<long long, long long> GetNumberOfItemsInFolder(std::filesystem::path path, int depth);

	
//	MediaAlbumListPtr _AlbumList;
};

