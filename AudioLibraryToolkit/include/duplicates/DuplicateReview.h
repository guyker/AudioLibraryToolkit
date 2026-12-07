#pragma once

#include <filesystem>
#include <functional>
#include <iosfwd>
#include <cstddef>
#include <utility>
#include <vector>

namespace DuplicateReview
{
    struct Options
    {
        std::filesystem::path outputRoot;
        std::vector<std::filesystem::path> libraryRoots;
    };

    enum class Action { Continue, Stop, Error };

    struct Result
    {
        Action action{ Action::Continue };
        int copiedAlbum{ 0 };
        std::filesystem::path destination;
    };

    bool IsSameOrChildPath(const std::filesystem::path& candidate,
        const std::filesystem::path& base);

    Result ReviewPair(const std::filesystem::path& first, const std::filesystem::path& second,
        const std::vector<std::filesystem::path>& libraryRoots,
        const std::filesystem::path& outputRoot, bool openFolders,
        std::istream& input, std::ostream& output);

    struct GroupResult
    {
        Action action{ Action::Continue };
        std::vector<std::size_t> copiedAlbums; // indexes into the reviewed album list
        std::vector<std::filesystem::path> destinations;
    };

    using ConfirmedCopy = std::function<void(const std::vector<bool>& copied, const std::function<void()>& copy)>;

    // Reviews a group of two or more duplicate albums. Albums can be copied to quarantine one at a time,
    // each with an explicit COPY confirmation; source albums are never modified. At least one album always
    // remains; selections that would disconnect the remaining direct-match graph are refused.
    GroupResult ReviewGroup(const std::vector<std::filesystem::path>& albums,
        const std::vector<std::pair<std::size_t, std::size_t>>& directMatches,
        const std::vector<std::filesystem::path>& libraryRoots,
        const std::filesystem::path& outputRoot, bool offerOpenFolders,
        std::istream& input, std::ostream& output,
        const ConfirmedCopy& runConfirmedCopy = {});
}
