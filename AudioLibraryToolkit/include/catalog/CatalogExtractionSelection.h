#pragma once

#include "MediaRecord.h"

#include <algorithm>
#include <array>
#include <map>
#include <string>
#include <string_view>
#include <vector>

struct CatalogExtractionSelection
{
    bool rawTags{ true };
    bool findings{ true };
    bool integrity{ false };
    bool signal{ false };

    static bool FromProfile(std::string_view profile,
        const std::map<std::string, bool>& overrides,
        CatalogExtractionSelection& selection,
        std::string& error)
    {
        if (profile != "catalog" && profile != "standard" && profile != "advanced" &&
            profile != "integrity" && profile != "verify" && profile != "analysis" &&
            profile != "analyze") {
            error = "The catalog extraction profile is invalid.";
            return false;
        }

        const bool integrityProfile = profile == "integrity" || profile == "verify" ||
            profile == "analysis" || profile == "analyze";
        const bool analysisProfile = profile == "analysis" || profile == "analyze";
        selection = {
            true,
            true,
            integrityProfile,
            analysisProfile
        };
        for (const auto& [group, enabled] : overrides) {
            if (group == "rawTags") selection.rawTags = enabled;
            else if (group == "findings") selection.findings = enabled;
            else if (group == "integrity") selection.integrity = enabled;
            else if (group == "signal") selection.signal = enabled;
            else {
                error = "Unknown optional catalog extraction group: " + group;
                return false;
            }
        }
        if (selection.signal && !selection.integrity) {
            error = "The signal group requires the integrity group.";
            return false;
        }
        return true;
    }

    std::string ScanTier() const
    {
        return signal ? "analysis" : integrity ? "integrity" : "catalog";
    }

    std::string Profile() const
    {
        if (rawTags != true || findings != true) return "advanced";
        return signal ? "analyze" : integrity ? "verify" : "standard";
    }

    std::vector<std::string> GroupIds() const
    {
        std::vector<std::string> groups{ "G1", "G2", "G3" };
        if (rawTags) groups.emplace_back("G4");
        groups.emplace_back("G5");
        if (findings) groups.emplace_back("G6");
        if (integrity) groups.emplace_back("G7");
        if (signal) groups.emplace_back("G8");
        return groups;
    }

    bool Covers(const MediaRecord& record) const
    {
        const auto requested = GroupIds();
        return std::ranges::all_of(requested, [&](const std::string& group) {
            return std::ranges::find(record.extractionGroups, group) != record.extractionGroups.end();
        });
    }
};

inline constexpr std::array<std::string_view, 4> CatalogOptionalExtractionGroups{
    "rawTags", "findings", "integrity", "signal"
};
