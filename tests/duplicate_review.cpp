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
    require(fixture.review("1\n\nSTOP\n").copiedAlbum == 0,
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
    require(result.action == DuplicateReview::Action::Continue && result.copiedAlbum == choice,
        "Confirmed copy failed or did not pause afterward");
    require(snapshot(fixture.library) == sourceBefore, "Quarantine copy changed the source library");
    require(fs::equivalent(result.destination.parent_path().parent_path(), fixture.output / "quarantine"),
        "Copied album was not placed under quarantine");
    require(read(result.destination / "track.flac") == trackBytes, "Copied track changed");
    require(read(keep / "track.flac") == keepBytes, "Kept album changed");
    require(read(fixture.output / "quarantine" / "unrelated.txt") == "unrelated",
        "Unrelated quarantine output changed");
    require(read(fixture.output / "deleted" / "previous.txt") == "previous",
        "Previous deleted output changed");
    require(read(result.destination.parent_path() / "move.json").find("\"completed\"") != std::string::npos,
        "Completed copy receipt missing");
    if (choice == 1) {
        require(read(result.destination / "artwork" / "cover.jpg") == "picture", "Artwork was not copied");
        require(read(result.destination / "playlist.m3u") == "track.flac", "Playlist was not copied");
        require(fs::is_directory(result.destination / "empty"), "Empty subdirectory was not copied");
    }
    const auto secondCopy = DuplicateReview::ReviewPair;
    std::istringstream input("1\nCOPY\nSTOP\n");
    std::ostringstream messages;
    const auto repeat = secondCopy(keep, result.destination, { fixture.library },
        fixture.output, false, input, messages);
    require(repeat.copiedAlbum == 1 && repeat.action == DuplicateReview::Action::Stop,
        "Second copy or stop-after-copy failed");
    require(repeat.destination != result.destination && fs::exists(result.destination),
        "Repeated album name overwrote a prior copy");
    require(snapshot(fixture.library) == sourceBefore, "Repeated quarantine copy changed the source library");
}

void unsafeSelections()
{
    {
        Fixture fixture;
        const auto result = fixture.review("1\nCOPY\n", { fixture.first, fixture.library });
        require(result.action == DuplicateReview::Action::Error, "Library root could be copied");
        require(fs::exists(fixture.first / "track.flac"), "Refused root copy changed source");
    }
    {
        Fixture fixture;
        fixture.second = fixture.first / "nested";
        write(fixture.second / "track.flac", "nested album");
        require(fixture.review("1\nCOPY\n").action == DuplicateReview::Action::Error,
            "Nested kept album could be copied");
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
                "Album containing a directory link could be copied");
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
    require(restored,     "Quarantine copy did not restore its working directory");
    require(result.action == DuplicateReview::Action::Continue && result.copiedAlbum == 1,
        "Relative configured paths changed meaning while output was anchored");
    require(read(result.destination / "track.flac") == std::string(150000, 'x'),
        "Relative output did not preserve the album");
    require(snapshot(fixture.library) == sourceBefore, "Relative quarantine copy changed the source library");
}

void copiedPathContainment()
{
    Fixture fixture;
    const auto copied = fs::weakly_canonical(fixture.first);
    require(DuplicateReview::IsSameOrChildPath(fs::weakly_canonical(fixture.first), copied),
        "Copied album was not excluded from later pairs");
    require(DuplicateReview::IsSameOrChildPath(fs::weakly_canonical(fixture.first / "artwork"), copied),
        "Copied descendant was not excluded from later pairs");
    require(!DuplicateReview::IsSameOrChildPath(fs::weakly_canonical(fixture.second), copied) &&
        !DuplicateReview::IsSameOrChildPath(fs::weakly_canonical(fixture.library), copied) &&
        !DuplicateReview::IsSameOrChildPath(fs::path(copied.native() + fs::path("-other").native()), copied),
        "Copying an album incorrectly excluded other albums");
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
    require(invalid.action == DuplicateReview::Action::Continue && invalid.copiedAlbums.empty(),
        "Invalid or cancelled group choices copied an album");
    require(invalidText.find("Invalid choice") != std::string::npos, "Invalid group choice not reported");
    require(!fs::exists(fixture.output), "Cancelled group review created output");

    const auto [blocked, blockedText] = run("2\nSTOP\n");
    require(blocked.action == DuplicateReview::Action::Stop && blocked.copiedAlbums.empty(),
        "Quarantining the bridge album in a non-clique group was allowed");
    require(blockedText.find("remaining albums would split into groups") != std::string::npos,
        "Disconnected-group refusal was not explained");

    const auto sourceBefore = snapshot(fixture.library);
    const auto [copied, copiedText] = run("1\nCOPY\n2\nCOPY\n\n");
    require(copied.action == DuplicateReview::Action::Continue &&
        copied.copiedAlbums == std::vector<std::size_t>{ 0, 1 } && copied.destinations.size() == 2,
        "Group review did not copy the chosen albums in order");
    require(snapshot(fixture.library) == sourceBefore, "Group quarantine changed the source library");
    require(read(copied.destinations[0] / "track.flac") == std::string(150000, 'x') &&
        read(copied.destinations[1] / "track.flac") == "keep", "Group copy changed album content");
    require(copiedText.find("[quarantined]") != std::string::npos,
        "Quarantined album not marked in the group list");
    require(copiedText.find("Direct matches: 1-2 2-3") != std::string::npos,
        "Direct match relationships were not displayed");
}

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
        unsafeSelections();
        relativePaths();
        copiedPathContainment();
        reviewGroup();
#ifdef _WIN32
        failedCopy();
#endif
        return 0;
    }
    catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
