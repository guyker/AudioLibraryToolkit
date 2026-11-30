#include "DuplicateReview.h"
#include "CommonUtils.h"
#include "PlatformUtils.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>

#ifdef _WIN32
#include <windows.h>
#endif

namespace fs = std::filesystem;

namespace
{
void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

void write(const fs::path& path, const std::string& content)
{
    fs::create_directories(path.parent_path());
    std::ofstream file(path, std::ios::binary);
    file << content;
    file.close();
    require(static_cast<bool>(file), "Could not write fixture");
}

std::string read(const fs::path& path)
{
    std::ifstream file(path, std::ios::binary);
    require(static_cast<bool>(file), "Could not read fixture");
    return { std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>() };
}

// Full snapshot of a source tree: entry type, bytes and modification time for every entry.
std::map<fs::path, std::string> snapshot(const fs::path& root)
{
    std::map<fs::path, std::string> entries;
    for (const auto& entry : fs::recursive_directory_iterator(root)) {
        const auto relative = entry.path().lexically_relative(root);
        const auto stamp = std::to_string(fs::last_write_time(entry.path()).time_since_epoch().count());
        entries[relative] = entry.is_directory() ? "dir|" + stamp : "file|" + stamp + "|" + read(entry.path());
    }
    return entries;
}

struct Fixture
{
    fs::path root;
    fs::path library, first, second, output;

    explicit Fixture(bool longPath = false)
    {
        root = fs::temp_directory_path() / ("afc-duplicate-review-" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
#ifdef _WIN32
        if (longPath) root = fs::path(L"\\\\?\\" + fs::absolute(root).native());
#endif
        library = root / "library";
        first = library / CommonUtils::path_from_utf8("album-\xc3\xa9");
        second = library / "second";
        output = root / "out";
        if (longPath) output /= fs::path(std::string(100, 'a')) / std::string(100, 'b');
        write(first / "track.flac", std::string(150000, 'x'));
        write(first / "artwork" / "cover.jpg", "picture");
        write(first / "playlist.m3u", "track.flac");
        fs::create_directories(first / "empty");
        write(second / "track.flac", "keep");
    }

    ~Fixture()
    {
        std::error_code ec;
        fs::remove_all(root, ec);
        if (ec) std::cerr << "Fixture cleanup failed: " << ec.message() << '\n';
    }

    DuplicateReview::Result review(const std::string& choices,
        const std::vector<fs::path>& roots = {})
    {
        std::istringstream input(choices);
        std::ostringstream messages;
        return DuplicateReview::ReviewPair(first, second,
            roots.empty() ? std::vector<fs::path>{ library } : roots,
            output, false, input, messages);
    }
};

void promptChoices()
{
    Fixture fixture;
    require(fixture.review("\n").action == DuplicateReview::Action::Continue,
        "Enter did not continue review");
    require(fixture.review("STOP\n").action == DuplicateReview::Action::Stop,
        "STOP did not stop review");
    require(fixture.review("").action == DuplicateReview::Action::Stop,
        "EOF did not stop review safely");
    require(fixture.review("invalid\nSTOP\n").action == DuplicateReview::Action::Stop,
        "Invalid input advanced without a valid choice");
    require(fixture.review("1\n\nSTOP\n").movedAlbum == 0,
        "Cancelled copy was executed");
    require(fixture.review("2\n").action == DuplicateReview::Action::Stop,
        "EOF at COPY confirmation was not safe");
    require(fs::exists(fixture.first / "track.flac") && fs::exists(fixture.second / "track.flac"),
        "Review or cancellation changed an album");
    require(!fs::exists(fixture.output), "Read-only review or cancellation created output");
}

void copyAlbum(int choice, bool longPath = false)
{
    Fixture fixture(longPath);
    const auto source = choice == 1 ? fixture.first : fixture.second;
    const auto keep = choice == 1 ? fixture.second : fixture.first;
    const auto trackBytes = read(source / "track.flac");
    const auto keepBytes = read(keep / "track.flac");
    write(fixture.output / "quarantine" / "unrelated.txt", "unrelated");
    write(fixture.output / "deleted" / "previous.txt", "previous");
    const auto sourceBefore = snapshot(fixture.library);
    const auto result = fixture.review(std::to_string(choice) + "\nCOPY\n\n");
    require(result.action == DuplicateReview::Action::Continue && result.movedAlbum == choice,
        "Confirmed copy failed or did not pause afterward");
    require(snapshot(fixture.library) == sourceBefore, "Quarantine copy changed the source library");
    require(fs::equivalent(result.destination.parent_path().parent_path(), fixture.output / "quarantine"),
        "Moved album was not placed under quarantine");
    require(read(result.destination / "track.flac") == trackBytes, "Moved track changed");
    require(read(keep / "track.flac") == keepBytes, "Kept album changed");
    require(read(fixture.output / "quarantine" / "unrelated.txt") == "unrelated",
        "Unrelated quarantine output changed");
    require(read(fixture.output / "deleted" / "previous.txt") == "previous",
        "Previous deleted output changed");
    require(read(result.destination.parent_path() / "move.json").find("\"completed\"") != std::string::npos,
        "Completed copy receipt missing");
    if (choice == 1) {
        require(read(result.destination / "artwork" / "cover.jpg") == "picture", "Artwork was not moved");
        require(read(result.destination / "playlist.m3u") == "track.flac", "Playlist was not moved");
        require(fs::is_directory(result.destination / "empty"), "Empty subdirectory was not moved");
    }
    const auto secondMove = DuplicateReview::ReviewPair;
    std::istringstream input("1\nCOPY\nSTOP\n");
    std::ostringstream messages;
    const auto repeat = secondMove(keep, result.destination, { fixture.library },
        fixture.output, false, input, messages);
    require(repeat.movedAlbum == 1 && repeat.action == DuplicateReview::Action::Stop,
        "Second move or stop-after-move failed");
    require(repeat.destination != result.destination && fs::exists(result.destination),
        "Repeated album name overwrote a prior copy");
    require(snapshot(fixture.library) == sourceBefore, "Repeated quarantine copy changed the source library");
}

void unsafeMoves()
{
    {
        Fixture fixture;
        const auto result = fixture.review("1\nCOPY\n", { fixture.first, fixture.library });
        require(result.action == DuplicateReview::Action::Error, "Library root could be moved");
        require(fs::exists(fixture.first / "track.flac"), "Refused root move changed source");
    }
    {
        Fixture fixture;
        fixture.second = fixture.first / "nested";
        write(fixture.second / "track.flac", "nested album");
        require(fixture.review("1\nCOPY\n").action == DuplicateReview::Action::Error,
            "Nested kept album could be moved");
        require(fs::exists(fixture.second / "track.flac"), "Nested kept album changed");
    }
    {
        Fixture fixture;
        fixture.output = fixture.library / "out";
        require(fixture.review("1\nCOPY\n").action == DuplicateReview::Action::Error,
            "Deleted output inside source library accepted");
        require(fs::exists(fixture.first / "track.flac"), "Unsafe output changed source");
    }
    {
        Fixture fixture;
        std::error_code ec;
        fs::create_directory_symlink(fixture.second, fixture.first / "linked", ec);
        if (!ec) {
            require(fixture.review("1\nCOPY\n").action == DuplicateReview::Action::Error,
                "Album containing a directory link could be moved");
            require(fs::exists(fixture.first / "track.flac") &&
                read(fixture.second / "track.flac") == "keep", "Link refusal changed source");
        }
#ifndef _WIN32
        else throw std::runtime_error("Could not create symlink fixture");
#endif
    }
    {
        Fixture fixture;
        fs::create_directories(fixture.output);
        std::error_code ec;
        fs::create_directory_symlink(fixture.second, fixture.output / "quarantine", ec);
        if (!ec) {
            require(fixture.review("1\nCOPY\n").action == DuplicateReview::Action::Error,
                "Deleted output alias into the kept library accepted");
            require(read(fixture.first / "track.flac") == std::string(150000, 'x') &&
                read(fixture.second / "track.flac") == "keep",
                "Unsafe deleted output alias changed an album");
            require(std::distance(fs::directory_iterator(fixture.second), fs::directory_iterator{}) == 1,
                "Unsafe deleted output alias wrote into the kept album");
        }
#ifndef _WIN32
        else throw std::runtime_error("Could not create output symlink fixture");
#endif
    }
}

void relativePaths()
{
    Fixture fixture;
    const auto previous = fs::current_path();
    fixture.output = "out";
    const auto sourceBefore = snapshot(fixture.library);
    fs::current_path(fixture.root);
    const auto result = fixture.review("1\nCOPY\n\n", { fs::path("library") });
    const bool restored = fs::equivalent(fs::current_path(), fixture.root);
    fs::current_path(previous);
    require(restored, "Move did not restore its working directory");
    require(result.action == DuplicateReview::Action::Continue && result.movedAlbum == 1,
        "Relative configured paths changed meaning while output was anchored");
    require(read(result.destination / "track.flac") == std::string(150000, 'x'),
        "Relative output did not preserve the album");
    require(snapshot(fixture.library) == sourceBefore, "Relative quarantine copy changed the source library");
}

void movedPathContainment()
{
    Fixture fixture;
    const auto moved = fs::weakly_canonical(fixture.first);
    require(DuplicateReview::IsSameOrChildPath(fs::weakly_canonical(fixture.first), moved),
        "Moved album was not excluded from later pairs");
    require(DuplicateReview::IsSameOrChildPath(fs::weakly_canonical(fixture.first / "artwork"), moved),
        "Moved descendant was not excluded from later pairs");
    require(!DuplicateReview::IsSameOrChildPath(fs::weakly_canonical(fixture.second), moved) &&
        !DuplicateReview::IsSameOrChildPath(fs::weakly_canonical(fixture.library), moved) &&
        !DuplicateReview::IsSameOrChildPath(fs::path(moved.native() + fs::path("-other").native()), moved),
        "Moving an album incorrectly excluded other albums");
}

void reviewGroup()
{
    Fixture fixture;
    const auto third = fixture.library / "third";
    write(third / "track.flac", "third");
    const std::vector<fs::path> albums{ fixture.first, fixture.second, third };
    const std::vector<std::pair<std::size_t, std::size_t>> directMatches{ { 0, 1 }, { 1, 2 } };
    const auto run = [&](const std::string& choices) {
        std::istringstream input(choices);
        std::ostringstream messages;
        auto result = DuplicateReview::ReviewGroup(albums, directMatches, { fixture.library },
            fixture.output, false, input, messages);
        return std::pair{ result, messages.str() };
    };
    const auto [invalid, invalidText] = run("0\n4\nabc\n2\nno\n\n");
    require(invalid.action == DuplicateReview::Action::Continue && invalid.movedAlbums.empty(),
        "Invalid or cancelled group choices moved an album");
    require(invalidText.find("Invalid choice") != std::string::npos, "Invalid group choice not reported");
    require(!fs::exists(fixture.output), "Cancelled group review created output");

    const auto [blocked, blockedText] = run("2\nSTOP\n");
    require(blocked.action == DuplicateReview::Action::Stop && blocked.movedAlbums.empty(),
        "Moving the bridge album in a non-clique group was allowed");
    require(blockedText.find("remaining albums would split into groups") != std::string::npos,
        "Disconnected-group refusal was not explained");

    const auto sourceBefore = snapshot(fixture.library);
    const auto [moved, movedText] = run("1\nCOPY\n2\nCOPY\n\n");
    require(moved.action == DuplicateReview::Action::Continue &&
        moved.movedAlbums == std::vector<std::size_t>{ 0, 1 } && moved.destinations.size() == 2,
        "Group review did not copy the chosen albums in order");
    require(snapshot(fixture.library) == sourceBefore, "Group quarantine changed the source library");
    require(read(moved.destinations[0] / "track.flac") == std::string(150000, 'x') &&
        read(moved.destinations[1] / "track.flac") == "keep", "Group copy changed album content");
    require(movedText.find("[quarantined]") != std::string::npos,
        "Quarantined album not marked in the group list");
    require(movedText.find("Direct matches: 1-2 2-3") != std::string::npos,
        "Direct match relationships were not displayed");
}

void moveGroup()
{
    Fixture fixture;
    const auto third = fixture.library / "third";
    write(third / "track.flac", "third");
    const std::vector<fs::path> albums{ fixture.first, fixture.second, third };
    const std::vector<std::pair<std::size_t, std::size_t>> directMatches{ { 0, 1 }, { 1, 2 }, { 0, 2 } };
    const auto run = [&](const std::string& choices) {
        std::istringstream input(choices);
        std::ostringstream messages;
        auto result = DuplicateReview::ReviewGroup(albums, directMatches, { fixture.library },
            fixture.output, false, input, messages, true);
        return std::pair{ result, messages.str() };
    };
    const auto trackTime = fs::last_write_time(fixture.first / "track.flac");
    const auto [cancelled, cancelledText] = run("1\nCOPY\n\n");
    require(cancelled.movedAlbums.empty() && fs::exists(fixture.first / "track.flac"),
        "Move mode accepted COPY as a move confirmation");
    require(cancelledText.find("Type MOVE to confirm") != std::string::npos, "Move confirmation not shown");

    const auto keptBefore = snapshot(fixture.second);
    const auto [moved, movedText] = run("1\nMOVE\n3\nMOVE\n2\n\n");
    require(moved.action == DuplicateReview::Action::Continue &&
        moved.movedAlbums == std::vector<std::size_t>{ 0, 2 } && moved.destinations.size() == 2,
        "Move mode did not move exactly the chosen albums");
    require(!fs::exists(fixture.first) && !fs::exists(third), "Moved source albums still exist");
    require(snapshot(fixture.second) == keptBefore, "The remaining album was changed");
    require(movedText.find("Invalid choice") != std::string::npos,
        "Selecting the last remaining album was not refused");
    const auto removedRoot = fs::weakly_canonical(fixture.output / "removed-duplicates");
    require(DuplicateReview::IsSameOrChildPath(fs::weakly_canonical(moved.destinations[0]), removedRoot),
        "Moved album is not under the removed-duplicates output folder");
    require(read(moved.destinations[0] / "track.flac") == std::string(150000, 'x') &&
        read(moved.destinations[0] / "artwork" / "cover.jpg") == "picture" &&
        fs::is_directory(moved.destinations[0] / "empty") &&
        fs::last_write_time(moved.destinations[0] / "track.flac") == trackTime,
        "Moved album content differs");
    require(read(moved.destinations[0].parent_path() / "move.json").find("\"state\":\"moved\"") !=
        std::string::npos, "Move receipt does not record completion");
    require(!fs::exists(fixture.output / "quarantine"), "Move mode wrote to the quarantine folder");
}

#ifdef _WIN32
void failedMoveRemoval()
{
    Fixture fixture;
    const auto locked = fixture.first / "artwork" / "cover.jpg";
    const auto handle = CreateFileW(locked.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    require(handle != INVALID_HANDLE_VALUE, "Could not lock source fixture");
    std::istringstream input("1\nMOVE\n");
    std::ostringstream messages;
    const auto result = DuplicateReview::ReviewGroup({ fixture.first, fixture.second }, { { 0, 1 } },
        { fixture.library }, fixture.output, false, input, messages, true);
    CloseHandle(handle);
    require(result.action == DuplicateReview::Action::Error, "Locked source removal unexpectedly succeeded");
    require(fs::exists(locked) && fs::exists(fixture.first / "track.flac"),
        "Failed removal deleted source files beyond the failure point");
    bool receiptFound = false;
    for (const auto& entry : fs::directory_iterator(fixture.output / "removed-duplicates")) {
        const auto receipt = read(entry.path() / "move.json");
        receiptFound = receipt.find("\"state\":\"removing-source\"") != std::string::npos;
        require(read(entry.path() / fixture.first.filename() / "track.flac") == std::string(150000, 'x'),
            "Verified copy was not retained after a failed source removal");
    }
    require(receiptFound, "Receipt does not show the interrupted source removal");
}
#endif

#ifdef _WIN32
void failedCopy()
{
    Fixture fixture;
    const auto source = fixture.first / "artwork" / "cover.jpg";
    const auto sourceBefore = snapshot(fixture.library);
    const auto handle = CreateFileW(source.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    require(handle != INVALID_HANDLE_VALUE, "Could not lock source fixture");
    const auto result = fixture.review("1\nCOPY\n");
    CloseHandle(handle);
    require(result.action == DuplicateReview::Action::Error, "Locked source copy unexpectedly succeeded");
    require(snapshot(fixture.library) == sourceBefore, "Failed quarantine copy changed the source library");
}
#endif
}

int main()
{
    try {
        promptChoices();
        copyAlbum(1);
        copyAlbum(2);
        copyAlbum(1, true);
        unsafeMoves();
        relativePaths();
        movedPathContainment();
        reviewGroup();
        moveGroup();
#ifdef _WIN32
        failedCopy();
        failedMoveRemoval();
#endif
        return 0;
    }
    catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
