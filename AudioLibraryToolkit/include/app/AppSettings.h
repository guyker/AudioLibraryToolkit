#pragma once

#include <cstdint>

#include <filesystem>
#include <vector>
#include <tuple>
#include <codecvt>

#include <iostream>
#include <fstream>
#include <string>
#include <map>
#include <vector>
#include <filesystem>
#include <optional>
#include <stdexcept>

#include "CommonUtils.h"
#include "ConversionOptions.h"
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
};

// disabled: never write sidecars; optional: write by default, the run may turn them off;
// required: always write, a request to turn them off is rejected.
enum class MetadataSidecarPolicy { Disabled, Optional, Required };

struct MetadataSidecarSettings
{
	MetadataSidecarFormat Format{ MetadataSidecarFormat::Binary }; // Binary, Json or Both
	MetadataSidecarPolicy ConvertToFlac{ MetadataSidecarPolicy::Disabled };
	MetadataSidecarPolicy ConvertToMp3{ MetadataSidecarPolicy::Disabled };
	MetadataSidecarPolicy ConvertToOpus{ MetadataSidecarPolicy::Disabled };
	MetadataSidecarPolicy ConvertToAac{ MetadataSidecarPolicy::Disabled };

	MetadataSidecarPolicy PolicyFor(AudioTarget target) const
	{
		switch (target) {
		case AudioTarget::Mp3: return ConvertToMp3;
		case AudioTarget::Opus: return ConvertToOpus;
		case AudioTarget::Aac: return ConvertToAac;
		default: return ConvertToFlac;
		}
	}

	static const char* PolicyKey(AudioTarget target)
	{
		switch (target) {
		case AudioTarget::Mp3: return "ConvertToMp3";
		case AudioTarget::Opus: return "ConvertToOpus";
		case AudioTarget::Aac: return "ConvertToAac";
		default: return "ConvertToFlac";
		}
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
				errorMessage = std::string("Metadata sidecars are required for ") + AudioTargetName(target) +
					" conversion by MetadataSidecars." + PolicyKey(target) + " in the configuration.";
				return std::nullopt;
			}
			return Format;
		}
	}

	// A per-run choice overrides the policy, except that a required sidecar cannot be turned off.
	std::optional<MetadataSidecarFormat> Resolve(AudioTarget target,
		std::optional<MetadataSidecarFormat> requested, std::string& errorMessage) const
	{
		if (!requested) return Resolve(target, false, errorMessage);
		if (*requested == MetadataSidecarFormat::None) return Resolve(target, true, errorMessage);
		return requested;
	}
};

struct MediaDirectoryElement
{
	bool isActive{ true };
	std::string mediaPath{};
	std::optional<std::string> mediaName{};
	std::string libraryId{};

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
};



struct AppSettingsJson
{
	static constexpr bool isCustomAppConfigPath = true;

	static constexpr const char* DefaultConfigFileName = "config.json";
	// Commented template copied to the per-user configuration on first run.
	static constexpr const char* DefaultConfigTemplateFileName = "config.default.json";
	static constexpr const char* ConfigVersion = "1.13.0";
	static constexpr const char* DefaultDatabaseFileName = "all_albums.db";

	//APP Setting properties - START

	std::string Version{ ConfigVersion };
	
	std::string OutDirectory{};
	std::string DatabaseFileName{ DefaultDatabaseFileName };

	int LogLevel { 1 };
	bool UseAsyncMetadataReads { true };
	bool Incremental{ true };
	// Default original FLAC metadata archive format for catalog runs; legacy booleans map to none/binary.
	MetadataSidecarFormat ScanFlacMetadataArchives{ MetadataSidecarFormat::None };
	std::string ScanTier{ "catalog" };
	// Per-run catalog overrides; not serialized into the user configuration.
	std::map<std::string, bool> CatalogGroupOverrides{};
	std::string CatalogDatabasePath{};
	std::string CatalogStorageKind{ "auto" };
	int MetadataScanMaxThreads{ 0 };
	int DecodeWorkers{ 0 };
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
	// Conversion run defaults; CLI/worker/menu choices take precedence.
	int ParallelJobs{ 0 }; // 0 automatic; 1-16 concurrent audio encodes
	bool ContinueOnError{ false };
	bool Playlists{ false }; // write <folder>.m3u8 in each converted output folder
	bool SplitCueSheets{ false }; // lossy targets: split single-file albums into tracks by their .cue sheet (FLAC uses Tools.FFmpeg.Flac.Cue)
	std::string LossySources{ "skip" }; // lossy targets: skip, copy or transcode lossy sources
	std::string ReplayGain{ "off" }; // lossy targets: off, track or album ReplayGain 2.0 tags
	// Named run defaults (convert --preset / worker preset); explicit run choices take precedence.
	std::vector<ConversionPreset> Presets{
		{ "portable-mp3", AudioTarget::Mp3, 2, std::nullopt, 600, true, ReplayGainMode::Album, std::nullopt },
		{ "phone-opus", AudioTarget::Opus, std::nullopt, 128, std::nullopt, true, ReplayGainMode::Album, std::nullopt },
		{ "apple-aac", AudioTarget::Aac, std::nullopt, 256, std::nullopt, std::nullopt, ReplayGainMode::Album, std::nullopt },
	};
	const ConversionPreset* FindPreset(std::string_view name) const
	{
		for (const auto& preset : Presets) if (preset.Name == name) return &preset;
		return nullptr;
	}
	std::vector<std::string> CatalogExtensions{ ".flac", ".mp3" };
	double DuplicateDurationToleranceSeconds{ 2.0 }; // minimum absolute duplicate duration tolerance
	bool DuplicateFuzzyNames{ false };
	bool DuplicateStripEditionText{ false };
	bool DuplicatePartialMatches{ false };
	int DuplicatePartialMinCoverage{ 80 }; // percent of the larger album's tracks
	RepairIntegrity::Categories RepairCategories{};
	FFmpegToolSettings FFmpeg{};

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
	// Merges session-scoped FLAC settings (JSON text with the same keys as Tools.FFmpeg.Flac; partial nested objects
	// are allowed) over `flac`. Nothing is changed when the overrides are invalid; the configuration is never written.
	static bool ApplyFlacOverrides(const std::string& overridesJson, FlacFormatSettings& flac,
		std::string& errorMessage);

	static AppSettingsJson GetDefaultSettings()
	{
		return {};
	}

private:
	static std::shared_ptr<AppSettingsJson> AppSettingsInstance;

};
