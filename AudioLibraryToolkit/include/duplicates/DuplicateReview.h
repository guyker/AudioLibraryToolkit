#pragma once

#include <filesystem>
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
        // Only an explicit worker duplicate-removal request sets this. When true, selected albums are
        // copied to OutputLayout::RemovedDuplicates, verified, and only then removed from the source
        // library. This is the single sanctioned source-library modification in the toolkit.
        bool moveSources{ false };
    };

    enum class Action { Continue, Stop, Error };

    struct Result
    {
        Action action{ Action::Continue };
        int movedAlbum{ 0 };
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
        std::vector<std::size_t> movedAlbums; // indexes into the reviewed album list
        std::vector<std::filesystem::path> destinations;
    };

    // Reviews a group of two or more duplicate albums. Albums can be copied to quarantine one at a time,
    // each with an explicit COPY confirmation; source albums are not modified. With moveSources, the
    // confirmation is MOVE and each selected album is copied to removed-duplicates, verified, and then its
    // verified files are removed from the source. At least one album always remains; selections that would
    // disconnect the remaining direct-match graph are refused. movedAlbums lists the processed albums.
    GroupResult ReviewGroup(const std::vector<std::filesystem::path>& albums,
        const std::vector<std::pair<std::size_t, std::size_t>>& directMatches,
        const std::vector<std::filesystem::path>& libraryRoots,
        const std::filesystem::path& outputRoot, bool openFolders,
        std::istream& input, std::ostream& output, bool moveSources = false);
}
