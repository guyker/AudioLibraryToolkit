#pragma once

#include <cstdint>

#include <filesystem>
#include <vector>
#include <tuple>
#include <codecvt>

#include <iostream>
#include <fstream>
#include <string>
#include <vector>
#include <filesystem>
#include <optional>
#include <stdexcept>

#include "CommonUtils.h"
#include "ConversionOptions.h"
#include "OutputLayout.h"
#include "RepairCategoryOptions.h"
// RapidJSON headers
#include "rapidjson/document.h"
#include "rapidjson/writer.h"
#include "rapidjson/stringbuffer.h"
#include "rapidjson/prettywriter.h" // For formatted output

//#include "rapidjson/rapidjson.h" 
//#include "rapidjson/document.h"
//#include "rapidjson/istreamwrapper.h"
//#include "rapidjson/writer.h"
//#include "rapidjson/stringbuffer.h"
//#include "rapidjson/ostreamwrapper.h"
//#include "rapidjson/stringbuffer.h"
//
//
//#include "rapidjson/document.h"
//#include "rapidjson/writer.h"
//#include "rapidjson/stringbuffer.h"


namespace fs = std::filesystem;
using namespace rapidjson;

struct FLACEncodingSettings
{
	std::wstring ffmpeg_exe_name{ L"bundled" };
	std::wstring ffmpeg_convert_24bit_flac;
	std::wstring ffmpeg_get_metadata_tags;
};

// disabled: never write sidecars; optional: write by default, the run may turn them off;
// required: always write, a request to turn them off is rejected.
enum class MetadataSidecarPolicy { Disabled, Optional, Required };

struct MetadataSidecarSettings
{
	MetadataSidecarFormat Format{ MetadataSidecarFormat::Binary }; // Binary or Json
	MetadataSidecarPolicy ConvertToFlac{ MetadataSidecarPolicy::Disabled };
	MetadataSidecarPolicy ConvertToMp3{ MetadataSidecarPolicy::Disabled };

	MetadataSidecarPolicy PolicyFor(AudioTarget target) const
	{
		return target == AudioTarget::Mp3 ? ConvertToMp3 : ConvertToFlac;
	}

	// Effective format for one run; nullopt (with errorMessage) when a required sidecar is turned off.
	std::optional<MetadataSidecarFormat> Resolve(AudioTarget target, bool disableRequested,
		std::string& errorMessage) const
	{
		switch (PolicyFor(target)) {
		case MetadataSidecarPolicy::Disabled:
			return MetadataSidecarFormat::None;
		case MetadataSidecarPolicy::Optional:
			return disableRequested ? MetadataSidecarFormat::None : Format;
		default:
			if (disableRequested) {
				errorMessage = std::string("Metadata sidecars are required for ") +
					(target == AudioTarget::Mp3 ? "MP3" : "FLAC") +
					" conversion by MetadataSidecars." +
					(target == AudioTarget::Mp3 ? "ConvertToMp3" : "ConvertToFlac") + " in the configuration.";
				return std::nullopt;
			}
			return Format;
		}
	}
};

struct MediaDirectoryElement
{
	bool isActive{ true };
	std::string mediaPath{};
	std::optional<std::string> mediaName{};

	std::string outputName() const
	{
		std::string name = mediaName.value_or(std::string("data"));
		constexpr std::size_t maxUtf8Bytes = 180;
		if (name.size() > maxUtf8Bytes) {
			std::size_t length = maxUtf8Bytes;
			while (length > 0 &&
				(static_cast<unsigned char>(name[length]) & 0xC0) == 0x80) {
				--length;
			}
			name.resize(length);
		}
		return name;
	}

	std::filesystem::path getMediaJsonPath(const std::filesystem::path& outDir, int count) const
	{
		std::string fileName = outputName();
		if (count > 0)
		{
			fileName += std::string("_") + std::to_string(count);
		}
		fileName += ".json";
		return outDir / CommonUtils::path_from_utf8(mediaName.value_or("")) /
			CommonUtils::path_from_utf8(std::string("media_out_") + fileName);
	}

	std::filesystem::path getMediaDBPath(const std::filesystem::path& outDir) const
	{
		return OutputLayout::Database(outDir, CommonUtils::path_from_utf8(outputName())) /
			CommonUtils::path_from_utf8("catalog-v2.sqlite");
	}
};



struct AppSettingsJson
{
	static constexpr bool isCustomAppConfigPath = true;

	static constexpr const char* DefaultConfigFileName = "config.json";
	// Commented template copied to the per-user configuration on first run.
	static constexpr const char* DefaultConfigTemplateFileName = "config.default.json";
	static constexpr const char* ConfigVersion = "1.1.0";
	static constexpr const char* DefaultDatabaseFileName = "all_albums.db";

	//APP Setting properties - START

	std::string Version{ ConfigVersion };
	
	std::string OutDirectory{};
	std::string DatabaseFileName{};

	int LogLevel { 1 };
	bool UseAsyncMetadataReads { true };
	bool Incremental{ true };
	bool ScanFlacMetadataArchives{ false };
	std::string ScanTier{ "catalog" };
	int MetadataScanMaxThreads{ 0 };
	int DecodeWorkers{ 0 };
	bool ExtraAudioQualityMetrics{ false };
	int MinMatchingTracksForDuplicate{ 1 };
	int SizeMatchPercentageThreshold{ 1 }; // legacy name; duplicate track-duration tolerance in percent of the longer track
	int RecursionDirectorySearchDepth{ 10 }; // max depth for recursive search
	int AlbumsSplitThreshold{ 2000 }; // max number of album in each chunk (this help with memory usage and performance)
	std::uint64_t JsonBatchTargetBytes{ 0 };

	FLACEncodingSettings FLACSettings{};
	std::vector<MediaDirectoryElement> MediaDirectoryList{};
	MetadataSidecarSettings MetadataSidecars{};
	// MP3 tag issues with several resolutions: "ask" (menu prompts; CLI stops) or "auto" (recommended).
	std::string TagIssueResolution{ "ask" };
	std::vector<std::string> CatalogExtensions{ ".flac", ".mp3" };
	double DuplicateDurationToleranceSeconds{ 2.0 }; // minimum absolute duplicate duration tolerance
	bool DuplicateFuzzyNames{ false };
	bool DuplicateStripEditionText{ false };
	bool DuplicatePartialMatches{ false };
	int DuplicatePartialMinCoverage{ 80 }; // percent of the larger album's tracks
	RepairIntegrity::Categories RepairCategories{};

	//APP Setting properties - END


	bool loadFromFile(const std::filesystem::path& filename);
	// Parses JSON text (comments allowed) over the current values, with the same validation as loadFromFile.
	bool loadFromJsonText(const std::string& text);
	void saveToFile(const std::filesystem::path& filename) const;
	std::string toJsonString() const;


	static std::shared_ptr<AppSettingsJson> AppSetting();
	static std::shared_ptr<AppSettingsJson> LoadForCommandLine(
		const std::optional<std::filesystem::path>& explicitConfigPath,
		std::string& errorMessage);
	// First existing template beside the executable or in the installed data directory.
	static std::optional<std::filesystem::path> FindDefaultConfigTemplate();
	// Creates configPath from built-in defaults.
	static bool CreateInitialConfiguration(const std::filesystem::path& configPath,
		bool interactive, std::istream& input, std::ostream& output, std::string& errorMessage);
	// Creates configPath from templatePath when it is a valid template, otherwise from built-in defaults.
	static bool CreateInitialConfiguration(const std::filesystem::path& configPath,
		const std::optional<std::filesystem::path>& templatePath,
		bool interactive, std::istream& input, std::ostream& output, std::string& errorMessage,
		bool allowIncomplete = false);
	// Creates an editable, empty backend config from the shipped template or built-in defaults.
	static bool CreateDefaultConfiguration(const std::filesystem::path& configPath,
		std::string& errorMessage);
	// Built-in defaults are overlaid by configPath (when not empty) and validated.
	static std::shared_ptr<AppSettingsJson> LoadWithDefaults(
		const std::filesystem::path& configPath, std::string& errorMessage);
	static std::filesystem::path ResolveConfigPath(
		const std::optional<std::filesystem::path>& explicitConfigPath, std::string& errorMessage);
	static bool ReadConfigurationSnapshot(const std::optional<std::filesystem::path>& explicitConfigPath,
		std::string& snapshotJson, std::string& errorMessage);
	static bool UpgradeConfiguration(const std::optional<std::filesystem::path>& explicitConfigPath,
		const std::optional<std::string>& expectedRevision, std::string& result, std::string& error);
	static bool ApplyConfigurationPatch(const std::optional<std::filesystem::path>& explicitConfigPath,
		const std::string& expectedRevision, const std::string& patchJson, bool persist,
		std::string& snapshotJson, std::string& errorMessage);

	static AppSettingsJson GetDefaultSettings()
	{
		AppSettingsJson appSettingsJson
		{	
			ConfigVersion,
			"",
			AppSettingsJson::DefaultDatabaseFileName,
			1,
			true, //UseAsyncMetadataReads
			true, //Incremental catalog scans
			false, //ScanFlacMetadataArchives
			"catalog", //ScanTier
			0, //MetadataScanMaxThreads (automatic)
			0, //DecodeWorkers (automatic)
			false, //ExtraAudioQualityMetrics
			1, //MinMatchingTracksForDuplicate
			1, //SizeMatchPercentageThreshold
			10, //RecursionDirectorySearchDepth
			2000, //AlbumsSplitThreshold
			0, //JsonBatchTargetBytes (disabled)
			{
				 L"bundled",
				 L"-map 0:a:0 -af aresample=osf=s16:osr=44100:dither_method=triangular -c:a flac -y -v warning -stats",
				 L"-v quiet -print_format json -show_format -show_streams -show_chapters",
			},
			{},
			{}, // MetadataSidecars: binary, disabled for both targets
			"ask", // TagIssueResolution
		};

		return appSettingsJson;
	}

private:
	static std::shared_ptr<AppSettingsJson> AppSettingsInstance;

};
