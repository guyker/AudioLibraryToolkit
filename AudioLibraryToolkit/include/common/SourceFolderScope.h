#pragma once

#include <algorithm>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace SourceFolderScope {

using Folders = std::vector<std::filesystem::path>;
using Libraries = std::map<std::string, Folders>;

inline bool IsRelativeFolder(std::string_view value)
{
    if (value.empty() || value.find_first_of("\\:") != std::string_view::npos ||
        value.find('\0') != std::string_view::npos) return false;
    while (true) {
        const auto slash = value.find('/');
        const auto component = value.substr(0, slash);
        if (component.empty() || component == "." || component == "..") return false;
        if (slash == std::string_view::npos) return true;
        value.remove_prefix(slash + 1);
    }
}

bool SameComponent(const std::filesystem::path& left, const std::filesystem::path& right);

inline bool Excludes(const Folders& folders, const std::filesystem::path& relativePath)
{
    return std::ranges::any_of(folders, [&](const auto& folder) {
        return std::ranges::mismatch(folder, relativePath, SameComponent).in1 == folder.end();
    });
}

}
