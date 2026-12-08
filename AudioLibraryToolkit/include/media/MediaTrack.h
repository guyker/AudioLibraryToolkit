#pragma once

#include <set>
#include <string>
#include <filesystem>
#include <vector>
#include <tuple>

#include "JsonUtils.h"
#include "CommonUtils.h"
#include <locale>
#include <codecvt>
#include "AppSettings.h"

#include "rapidjson/rapidjson.h" 
#include "rapidjson/document.h"
#include "rapidjson/istreamwrapper.h"
#include "rapidjson/writer.h"
#include "rapidjson/stringbuffer.h"
#include "rapidjson/ostreamwrapper.h"

#include "MediaInformation.h"
#include "MediaRecord.h"
#include "sqlite3.h"

namespace fs = std::filesystem;

// Define kFormatTag_* constants (adjust if defined elsewhere)
namespace MediaTrackConstants {
	constexpr const char* kFormatTag_title = "title";
	constexpr const char* kFormatTag_artist = "artist";
	constexpr const char* kFormatTag_album = "album";
	constexpr const char* kFormatTag_album_artist = "album_artist";
	constexpr const char* kFormatTag_genre = "genre";
	constexpr const char* kFormatTag_track = "track";
	constexpr const char* kFormatTag_track_total = "track_total";
	constexpr const char* kFormatTag_date = "date";
	constexpr const char* kFormatTag_year = "year";
	constexpr const char* kFormatTag_comment = "comment";
	constexpr const char* kFormatTag_disc = "disc";

	constexpr const char* kFormatTag_composer = "composer";
	constexpr const char* kFormatTag_publisher = "publisher";
	constexpr const char* kFormatTag_label = "label";
	constexpr const char* kFormatTag_organization = "organization";
	constexpr const char* kFormatTag_encoder = "encoder";
	constexpr const char* kFormatTag_encoded_by = "encoded_by";
	constexpr const char* kFormatTag_copyright = "copyright";
	constexpr const char* kFormatTag_album_dynamic_range = "album_dynamic_range";
	constexpr const char* kFormatTag_dynamic_range = "dynamic_range";
}

struct MediaTrack
{
	std::filesystem::path trackPath; //media file path / location
	uintmax_t fs_fileSize{ 0 };	//file size in bytes - calculated from File System
	FFprobeOutput formatInfo;	//media information / tags
	std::optional<std::wstring> mediaInfoString;	//media information / tags in json string

	//keep it last for agregation
	std::optional<std::string> LastErroString;
	std::optional<MediaRecord> catalogRecord;
	std::optional<std::filesystem::path> libraryRoot;
	std::vector<MediaDiagnostic> diagnostics;
	// True when this run reused the committed catalog record instead of reading the file.
	bool catalogRecordReused{ false };


	static bool IsFileConvertable(std::filesystem::path filePath)
	{
		//L".mp3", L".wav", L".flac", L".aac", L".ogg", L".wma", L".m4a"
		static const std::set<std::u8string> fileExtensionList = { u8".flac", u8".ape", u8".dsf", u8".dff", u8".dsd", u8".wv", u8".wav", u8".m2ts", u8".m4a" };
		auto fileExtension = FileExtension(filePath);

		return filePath.has_extension() && (fileExtensionList.find(fileExtension) != fileExtensionList.end());
	}

	static bool IsFileAcceptedAudioFile(std::filesystem::path filePath);

	static std::u8string FileExtension(const fs::path& path)
	{
		auto extension = path.extension().u8string();
		for (auto& character : extension) {
			if (character >= u8'A' && character <= u8'Z') {
				character = static_cast<char8_t>(character + (u8'a' - u8'A'));
			}
		}
		return extension;
	}

	static bool IsValidMedia(const fs::directory_entry& entry)
	{
		if (entry.is_regular_file() && entry.path().has_extension())
		{
			auto fileEextension = entry.path().extension();
			if (IsFileAcceptedAudioFile(entry.path()))
			{
				return true;
			}
		}

		return false;
	}

	static bool IsValidMedia(std::filesystem::path path)
	{
		if (fs::is_regular_file(path) && path.has_extension())
		{
			auto fileEextension = path.extension();
			if (IsFileAcceptedAudioFile(path))
              //  #include <thread> // Add this include at the top of the file

                // Replace the problematic line with the following code
              //  std::this_thread::sleep_for(std::chrono::milliseconds(500));
			{
				return true;
			}
		}

		return false;
	}

	//returns media information (json string and media objec) from a media file (on file system)
	static MetadataReadResult ReadMetadataInfoFromFile(
		std::filesystem::path mediaFilePath);

	static bool CompareAudioTracks(const std::vector<MediaTrack>& mediaInfoList1, const std::vector<MediaTrack>& mediaInfoList2);
	static std::string GenerateComparisonReport(const std::vector<MediaTrack>& mediaInfoList1, const std::vector<MediaTrack>& mediaInfoList2);


	static std::string toJsonString(const FFprobeOutput& output);

	static const std::string GetCreateTableSQL();
	static const std::string GetInsertSQLStatement();
	static bool ExportToDatabase(sqlite3_stmt* stmt, const std::wstring& albumPath, const MediaTrack& track);


	//parse media information from a json string
	static FFprobeOutput ParseFFprobeInformation(const Value& formatTag);
	static FFprobeOutput ParseFFprobeInformation(std::wstring jsonString);
};
