#pragma once

#include "AppSettings.h"
#include "CommonUtils.h"

#include <filesystem>
#include <string>

inline bool loadTestAppSettings(const std::filesystem::path& configDirectory,
    const std::filesystem::path& libraryRoot, std::string& error)
{
    std::error_code ec;
    std::filesystem::create_directories(configDirectory, ec);
    if (ec) {
        error = "Could not create test configuration directory: " + ec.message();
        return false;
    }

    auto settings = AppSettingsJson::GetDefaultSettings();
    settings.OutDirectory = CommonUtils::path_to_utf8(configDirectory / "test-output");
    settings.MediaDirectoryList.push_back({
        true, CommonUtils::path_to_utf8(libraryRoot), std::nullopt,
        "c0a80123-4567-489a-bcde-123456789abc"
    });
    const auto path = configDirectory / "test-config.json";
    settings.saveToFile(path);
    return AppSettingsJson::LoadForCommandLine(path, error) != nullptr;
}
