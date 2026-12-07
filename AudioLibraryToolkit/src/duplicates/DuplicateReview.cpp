#include "DuplicateReview.h"
#include "OutputLayout.h"

#include "CommonUtils.h"
#include "PlatformUtils.h"
#include "PreservationAudit.h"
#include "RunLogging.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <fstream>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>

#include <rapidjson/ostreamwrapper.h>
#include <rapidjson/writer.h>
#include <spdlog/spdlog.h>

#ifdef _WIN32
#include <windows.h>
#endif

namespace fs = std::filesystem;

namespace
{
fs::path ioPath(const fs::path& path)
{
#ifdef _WIN32
    auto value = PlatformUtils::WindowsLongPath(fs::absolute(path));
    if (value.rfind(L"\\\\?\\", 0) == 0) return fs::path(value);
    if (value.rfind(L"\\\\", 0) == 0) return fs::path(L"\\\\?\\UNC\\" + value.substr(2));
    return fs::path(L"\\\\?\\" + value);
#else
    return fs::absolute(path);
#endif
}

bool isLink(const fs::path& path)
{
#ifdef _WIN32
    const auto attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        throw fs::filesystem_error("Cannot inspect duplicate review entry", path,
            std::error_code(static_cast<int>(GetLastError()), std::system_category()));
    }
    return (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
    return fs::is_symlink(fs::symlink_status(path));
#endif
}

struct Entry
{
    bool directory;
    std::uintmax_t size;
    fs::file_time_type modified;
    bool operator==(const Entry&) const = default;
};

using Inventory = std::map<fs::path, Entry>;

void validateEntryPath(const fs::path& root, const fs::path& relative)
{
    auto path = root;
    if (isLink(path)) throw std::runtime_error("Album path became a link or reparse point.");
    for (const auto& component : relative) {
        path /= component;
        if (isLink(path)) throw std::runtime_error("Album entry became a link or reparse point.");
    }
}

Inventory inventory(const fs::path& source)
{
    if (isLink(source) || !fs::is_directory(source)) {
        throw std::runtime_error("Album must be a real directory, not a link or reparse point.");
    }
    Inventory entries;
    for (const auto& entry : fs::recursive_directory_iterator(source)) {
        if (isLink(entry.path())) {
            throw std::runtime_error("Album contains a link or reparse point; copy refused.");
        }
        const auto status = entry.symlink_status();
        const bool directory = fs::is_directory(status);
        if (!directory && !fs::is_regular_file(status)) {
            throw std::runtime_error("Album contains an unsupported filesystem entry; copy refused.");
        }
        entries.emplace(entry.path().lexically_relative(source),
            Entry{ directory, directory ? 0 : entry.file_size(),
                directory ? fs::file_time_type{} : entry.last_write_time() });
    }
    return entries;
}

void verifyFile(const fs::path& source, const fs::path& target)
{
    if (isLink(source) || isLink(target) ||
        !fs::is_regular_file(source) || !fs::is_regular_file(target) ||
        fs::file_size(source) != fs::file_size(target)) {
        throw std::runtime_error("Duplicate copy file verification failed.");
    }
    if (!PreservationAudit::VerifyCopy(source, target)) {
        throw std::runtime_error("Duplicate copy file bytes do not match or could not be read.");
    }
}

void writeReceipt(const fs::path& directory, const fs::path& source,
    const fs::path& destination, const char* state)
{
    std::ofstream file(directory / "move.json", std::ios::binary | std::ios::trunc);
    if (!file) throw std::runtime_error("Cannot write duplicate quarantine receipt.");
    rapidjson::OStreamWrapper stream(file);
    rapidjson::Writer<rapidjson::OStreamWrapper> writer(stream);
    const auto sourceText = CommonUtils::path_to_utf8(source);
    const auto destinationText = CommonUtils::path_to_utf8(destination);
    writer.StartObject();
    writer.Key("mode"); writer.String("copy");
    writer.Key("source"); writer.String(sourceText.data(), static_cast<rapidjson::SizeType>(sourceText.size()));
    writer.Key("destination"); writer.String(destinationText.data(), static_cast<rapidjson::SizeType>(destinationText.size()));
    writer.Key("state"); writer.String(state);
    writer.EndObject();
    file.flush();
    file.close();
    if (!file) throw std::runtime_error("Cannot finish duplicate quarantine receipt.");
}

void validateSelection(const fs::path& source, const fs::path& keep,
    const std::vector<fs::path>& roots, const fs::path& outputRoot)
{
    const auto sourceKey = fs::canonical(source);
    const auto keepKey = fs::canonical(keep);
    const auto outputKey = fs::weakly_canonical(outputRoot);
    const auto quarantineKey = fs::weakly_canonical(OutputLayout::Quarantine(outputRoot));
    if (DuplicateReview::IsSameOrChildPath(sourceKey, keepKey) ||
        DuplicateReview::IsSameOrChildPath(keepKey, sourceKey)) {
        throw std::runtime_error("Cannot quarantine identical, aliased or nested duplicate album folders.");
    }
    bool insideLibrary = false;
    for (const auto& root : roots) {
        const auto rootKey = fs::weakly_canonical(root);
        if (DuplicateReview::IsSameOrChildPath(rootKey, sourceKey)) {
            throw std::runtime_error("Cannot quarantine a library root or a folder containing a library root.");
        }
        insideLibrary = insideLibrary || DuplicateReview::IsSameOrChildPath(sourceKey, rootKey);
        for (const auto& outputPart : { outputKey, quarantineKey }) {
            if (DuplicateReview::IsSameOrChildPath(outputPart, rootKey) ||
                DuplicateReview::IsSameOrChildPath(rootKey, outputPart)) {
                throw std::runtime_error("Duplicate output folders must not overlap any source library.");
            }
        }
    }
    if (!insideLibrary) {
        throw std::runtime_error("Album is outside the known source libraries; quarantine refused.");
    }
    if (isLink(source)) throw std::runtime_error("Cannot quarantine an album link or reparse point.");
}

// Copies the album and verifies every byte without modifying the source.
void copyAlbumToQuarantine(const fs::path& source, const fs::path& keep,
    const std::vector<fs::path>& roots, const fs::path& outputRoot, const fs::path& destination)
{
    const auto base = OutputLayout::Quarantine(outputRoot);
    RunLogging::PhaseProgress inventoryProgress("Quarantine inventory",
        std::nullopt, "entries", CommonUtils::path_to_utf8(source), "quarantine.inventory");
    validateSelection(source, keep, roots, outputRoot);
    const auto originalKey = fs::canonical(source);
    const auto before = inventory(source);
    const auto fileCount = static_cast<std::size_t>(std::ranges::count_if(before,
        [](const auto& entry) { return !entry.second.directory; }));
    inventoryProgress.Finish();
    RunLogging::PhaseProgress copying("Quarantine copying and verification", fileCount * 2,
        "file steps processed", "", "quarantine.copy");
    PlatformUtils::ScopedCurrentDirectory anchor;
    if (!anchor.EnterValidatedDirectory(base, source, true)) {
        throw std::runtime_error("Cannot anchor duplicate output folder safely.");
    }
    const auto receiptDirectory = destination.parent_path();
    if (!fs::create_directory(receiptDirectory)) {
        throw std::runtime_error("Duplicate quarantine destination already exists; nothing was overwritten.");
    }
    writeReceipt(receiptDirectory, source, destination, "copying");
    if (!fs::create_directory(destination)) {
        throw std::runtime_error("Duplicate quarantine album destination already exists.");
    }
    for (const auto& [relative, entry] : before) {
        validateEntryPath(source, relative);
        validateEntryPath(destination, relative.parent_path());
        if (entry.directory) {
            if (!fs::create_directory(destination / relative)) {
                throw std::runtime_error("Duplicate quarantine directory collision.");
            }
        }
        else {
            copying.SetItem({ CommonUtils::path_to_utf8(relative), "Copying album file",
                std::nullopt, std::nullopt, std::nullopt });
            if (!fs::copy_file(source / relative, destination / relative, fs::copy_options::none)) {
                throw std::runtime_error("Duplicate quarantine file collision.");
            }
            fs::last_write_time(destination / relative, entry.modified);
            copying.Advance();
        }
    }
    const auto copied = inventory(destination);
    if (copied.size() != before.size()) {
        throw std::runtime_error("Duplicate quarantine inventory verification failed.");
    }
    for (const auto& [relative, entry] : before) {
        const auto found = copied.find(relative);
        if (found == copied.end() || entry.directory != found->second.directory ||
            entry.size != found->second.size) {
            throw std::runtime_error("Duplicate quarantine inventory verification failed.");
        }
        validateEntryPath(source, relative);
        validateEntryPath(destination, relative);
        if (!entry.directory) {
            copying.SetItem({ CommonUtils::path_to_utf8(relative), "Verifying copied file",
                std::nullopt, std::nullopt, std::nullopt });
            verifyFile(source / relative, destination / relative);
            copying.Advance();
        }
    }
    validateSelection(source, keep, roots, outputRoot);
    if (fs::canonical(source) != originalKey)
        throw std::runtime_error("Album path changed while copying; the copy is incomplete.");
    if (inventory(source) != before)
        throw std::runtime_error("Album contents changed while copying; the copy is incomplete.");
    if (!anchor.IsAnchored(base))
        throw std::runtime_error("Duplicate output anchor changed while copying.");
    writeReceipt(receiptDirectory, source, destination, "completed");
    copying.Finish();
    spdlog::info("Verified complete album copy at '{}'; the source album '{}' was not changed.",
        CommonUtils::path_to_utf8(destination), CommonUtils::path_to_utf8(source));
}

std::string readResponse(std::istream& input)
{
    std::string response;
    if (!std::getline(input, response)) {
        if (input.eof()) return "STOP";
        throw std::runtime_error("Cannot read duplicate review choice.");
    }
    const auto first = response.find_first_not_of(" \t\r");
    const auto last = response.find_last_not_of(" \t\r");
    return first == std::string::npos ? std::string{} : response.substr(first, last - first + 1);
}

fs::path newDestination(const fs::path& root, const fs::path& source)
{
    static std::atomic_uint64_t sequence{ 0 };
    const auto receiptDirectory = OutputLayout::Quarantine(root) /
        ("album-" + std::to_string(std::chrono::system_clock::now().time_since_epoch().count()) +
            "-" + std::to_string(sequence.fetch_add(1)));
    return receiptDirectory / source.filename();
}

std::string confirmCopy(const fs::path& source, const fs::path& destination,
    std::istream& input, std::ostream& output)
{
    output << "\nCopy entire folder to quarantine (including artwork and subfolders):\n  From: "
        << CommonUtils::path_to_utf8(source) << "\n  To: "
        << CommonUtils::path_to_utf8(destination)
        << "\nThe copy is verified. The source album is never modified or deleted; remove it yourself\n"
           "after review if wanted. Catalog JSON/databases are not updated.\n"
           "Type COPY to confirm, or press Enter to cancel: " << std::flush;
    return readResponse(input);
}
}

bool DuplicateReview::IsSameOrChildPath(const fs::path& candidate, const fs::path& base)
{
    auto left = candidate.begin();
    for (auto right = base.begin(); right != base.end(); ++right, ++left) {
        if (left == candidate.end()) return false;
#ifdef _WIN32
        if (CompareStringOrdinal(left->c_str(), static_cast<int>(left->native().size()),
                right->c_str(), static_cast<int>(right->native().size()), TRUE) != CSTR_EQUAL) return false;
#else
        if (*left != *right) return false;
#endif
    }
    return true;
}

DuplicateReview::Result DuplicateReview::ReviewPair(const fs::path& first, const fs::path& second,
    const std::vector<fs::path>& libraryRoots, const fs::path& outputRoot, bool openFolders,
    std::istream& input, std::ostream& output)
{
    Result result;
    try {
        const auto album1 = ioPath(first), album2 = ioPath(second), root = ioPath(outputRoot);
        std::vector<fs::path> roots;
        roots.reserve(libraryRoots.size());
        for (const auto& libraryRoot : libraryRoots) roots.push_back(ioPath(libraryRoot));
        if (openFolders) {
            PlatformUtils::OpenDirectory(album1);
            PlatformUtils::OpenDirectory(album2);
        }
        for (;;) {
            output << "\nDuplicate review:\n  1: " << CommonUtils::path_to_utf8(album1)
                << "\n  2: " << CommonUtils::path_to_utf8(album2)
                << "\nPress Enter to continue, STOP to finish";
            if (result.copiedAlbum == 0) output << ", or 1/2 to copy that entire album to quarantine (source is not changed)";
            output << ": " << std::flush;
            const auto response = readResponse(input);
            if (response.empty() || response == "CONTINUE") return result;
            if (response == "STOP") {
                result.action = Action::Stop;
                return result;
            }
            if (result.copiedAlbum != 0 || (response != "1" && response != "2")) {
                output << "Invalid choice; no additional action was taken.\n";
                continue;
            }
            const int selected = response == "1" ? 1 : 2;
            const auto& source = selected == 1 ? album1 : album2;
            const auto& keep = selected == 1 ? album2 : album1;
            validateSelection(source, keep, roots, root);
            result.destination = newDestination(root, source);
            const auto confirmation = confirmCopy(source, result.destination, input, output);
            if (confirmation == "STOP") {
                result.action = Action::Stop;
                return result;
            }
            if (confirmation != "COPY") {
                result.destination.clear();
                output << "Copy cancelled; nothing was written.\n";
                continue;
            }
            copyAlbumToQuarantine(source, keep, roots, root, result.destination);
            result.copiedAlbum = selected;
            output << "Album copied to " << CommonUtils::path_to_utf8(result.destination)
                << "\nThe source album was not changed; delete it yourself after review if wanted.\n";
        }
    }
    catch (const std::exception& error) {
        spdlog::error("Duplicate review failed: {}. Any partial quarantine copy is retained at '{}'; inspect the receipt "
            "before retrying. The source album was not changed.",
            error.what(), CommonUtils::path_to_utf8(result.destination));
        result.action = Action::Error;
        return result;
    }
}

DuplicateReview::GroupResult DuplicateReview::ReviewGroup(const std::vector<fs::path>& albums,
    const std::vector<std::pair<std::size_t, std::size_t>>& directMatches,
    const std::vector<fs::path>& libraryRoots, const fs::path& outputRoot, bool offerOpenFolders,
    std::istream& input, std::ostream& output,
    const ConfirmedCopy& runConfirmedCopy)
{
    GroupResult result;
    fs::path pendingDestination;
    try {
        std::vector<fs::path> paths;
        paths.reserve(albums.size());
        for (const auto& album : albums) paths.push_back(ioPath(album));
        for (const auto& [first, second] : directMatches) {
            if (first >= paths.size() || second >= paths.size() || first == second) {
                throw std::invalid_argument("Duplicate review contains an invalid direct-match pair.");
            }
        }
        const auto root = ioPath(outputRoot);
        std::vector<fs::path> roots;
        roots.reserve(libraryRoots.size());
        for (const auto& libraryRoot : libraryRoots) roots.push_back(ioPath(libraryRoot));
        std::vector<bool> copied(paths.size(), false);
        const auto remaining = [&] {
            return static_cast<std::size_t>(std::ranges::count(copied, false));
        };
        for (;;) {
            output << "\nDuplicate review:\n";
            output << "Direct matches:";
            if (directMatches.empty()) output << " none";
            for (const auto& [first, second] : directMatches) {
                output << ' ' << first + 1 << '-' << second + 1;
            }
            output << '\n';
            for (std::size_t index = 0; index < paths.size(); ++index) {
                output << "  " << index + 1 << ": " << CommonUtils::path_to_utf8(paths[index])
                    << (copied[index] ? "  [quarantined]" : "") << '\n';
            }
            const bool canCopy = remaining() > 1;
            output << "Press Enter to continue, STOP to finish";
            if (offerOpenFolders) output << ", OPEN to open the remaining album folders";
            if (canCopy) {
                output << ", or an album number to copy that entire album to quarantine (source is not changed)";
            }
            output << ": " << std::flush;
            const auto response = readResponse(input);
            if (response.empty() || response == "CONTINUE") return result;
            if (response == "STOP") {
                result.action = Action::Stop;
                return result;
            }
            if (offerOpenFolders && response == "OPEN") {
                for (std::size_t index = 0; index < paths.size(); ++index) {
                    if (!copied[index]) PlatformUtils::OpenDirectory(paths[index]);
                }
                continue;
            }
            std::size_t selected = 0;
            const bool numeric = !response.empty() && response.size() < 6 &&
                std::ranges::all_of(response, [](unsigned char c) { return std::isdigit(c) != 0; });
            if (numeric) selected = static_cast<std::size_t>(std::stoul(response));
            if (!canCopy || selected == 0 || selected > paths.size() || copied[selected - 1]) {
                output << "Invalid choice; no additional action was taken.\n";
                continue;
            }
            const auto sourceIndex = selected - 1;
            if (remaining() > 2) {
                std::vector<bool> reachable(paths.size(), false);
                std::size_t firstRemaining = paths.size();
                for (std::size_t index = 0; index < paths.size(); ++index) {
                    if (index != sourceIndex && !copied[index]) {
                        firstRemaining = index;
                        break;
                    }
                }
                std::vector<std::size_t> pending{ firstRemaining };
                reachable[firstRemaining] = true;
                while (!pending.empty()) {
                    const auto current = pending.back();
                    pending.pop_back();
                    for (const auto& [first, second] : directMatches) {
                        const auto next = first == current ? second : second == current ? first : paths.size();
                        if (next < paths.size() && next != sourceIndex && !copied[next] && !reachable[next]) {
                            reachable[next] = true;
                            pending.push_back(next);
                        }
                    }
                }
                const auto connectedCount = static_cast<std::size_t>(std::ranges::count(reachable, true));
                if (connectedCount != remaining() - 1) {
                    output << "Cannot quarantine this album: the remaining albums would split into groups without "
                        "direct matches.\n";
                    continue;
                }
            }
            const auto& source = paths[sourceIndex];
            std::optional<std::size_t> keepIndex;
            for (std::size_t index = 0; index < paths.size(); ++index) {
                if (index == sourceIndex || copied[index]) continue;
                validateSelection(source, paths[index], roots, root);
                if (!keepIndex) keepIndex = index;
            }
            pendingDestination = newDestination(root, source);
            const auto confirmation = confirmCopy(source, pendingDestination, input, output);
            if (confirmation == "STOP") {
                result.action = Action::Stop;
                return result;
            }
            if (confirmation != "COPY") {
                pendingDestination.clear();
                output << "Copy cancelled; nothing was written.\n";
                continue;
            }
            const auto copy = [&] { copyAlbumToQuarantine(source, paths[*keepIndex], roots, root, pendingDestination); };
            if (runConfirmedCopy) runConfirmedCopy(copied, copy);
            else copy();
            copied[sourceIndex] = true;
            result.copiedAlbums.push_back(sourceIndex);
            result.destinations.push_back(pendingDestination);
            output << "Album copied to " << CommonUtils::path_to_utf8(pendingDestination)
                << "\nThe source album was not changed; delete it yourself after review if wanted.\n";
            pendingDestination.clear();
        }
    }
    catch (const std::exception& error) {
        spdlog::error("Duplicate review failed: {}. Any partial quarantine copy is at '{}'; inspect the receipt "
            "before retrying. The source album was not changed.",
            error.what(), CommonUtils::path_to_utf8(pendingDestination));
        result.action = Action::Error;
        return result;
    }
}
