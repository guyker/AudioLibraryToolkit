
#include "PlatformUtils.h"




#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#include <conio.h>
#else
#include <codecvt>
#include <locale>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#include <sys/mount.h>
#endif
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#endif
#include <cerrno>
#include <algorithm>
#include <cstdlib>
#include <cstdio>
#include <fstream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <mutex>
#include <vector>
#include <spdlog/spdlog.h>
#include <iostream>
#include "CommonUtils.h"
#include "SourceFolderScope.h"

bool SourceFolderScope::SameComponent(const std::filesystem::path& left, const std::filesystem::path& right)
{
#ifdef _WIN32
    return CompareStringOrdinal(left.c_str(), static_cast<int>(left.native().size()),
        right.c_str(), static_cast<int>(right.native().size()), TRUE) == CSTR_EQUAL;
#else
    return left == right;
#endif
}

namespace PlatformUtils {

std::filesystem::path UserConfigDirectory()
{
#ifdef _WIN32
    const DWORD localAppDataLength = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
    if (localAppDataLength > 1) {
        std::vector<wchar_t> localAppData(localAppDataLength);
        const DWORD copied = GetEnvironmentVariableW(
            L"LOCALAPPDATA", localAppData.data(), localAppDataLength);
        if (copied > 0 && copied < localAppDataLength) {
            return std::filesystem::path(localAppData.data()) / L"AudioLibraryToolkit" / L"v1";
        }
    }
    throw std::runtime_error("Cannot locate the per-user configuration directory (LOCALAPPDATA is unavailable).");
#elif defined(__APPLE__)
    const char* home = std::getenv("HOME");
    if (home != nullptr && *home != '\0') {
        return std::filesystem::path(home) / "Library" / "Application Support" /
            "AudioLibraryToolkit" / "v1";
    }
    throw std::runtime_error("Cannot locate the per-user configuration directory (HOME is unavailable).");
#else
    const char* xdgConfigHome = std::getenv("XDG_CONFIG_HOME");
    if (xdgConfigHome != nullptr && *xdgConfigHome == '/') {
        return std::filesystem::path(xdgConfigHome) / "AudioLibraryToolkit" / "v1";
    }
    const char* home = std::getenv("HOME");
    if (home != nullptr && *home != '\0') {
        return std::filesystem::path(home) / ".config" / "AudioLibraryToolkit" / "v1";
    }
    throw std::runtime_error("Cannot locate the per-user configuration directory (HOME is unavailable).");
#endif
}

bool IsLocalCatalogStorage(const std::filesystem::path& path,
    std::string_view storageKind, std::string& error)
{
    error.clear();
    if (storageKind == "network") {
        error = "Catalog.StorageKind is network; network-hosted SQLite catalogs are unsupported.";
        return false;
    }
    if (storageKind != "auto" || path.empty()) {
        error = "Catalog storage classification is invalid or the database path is empty.";
        return false;
    }

    std::error_code ec;
    auto candidate = std::filesystem::absolute(path, ec);
    if (ec) {
        error = "Cannot resolve catalog database location: " + ec.message();
        return false;
    }
    while (!candidate.empty() && !std::filesystem::exists(candidate, ec)) {
        if (ec) {
            error = "Cannot inspect catalog database location: " + ec.message();
            return false;
        }
        const auto parent = candidate.parent_path();
        if (parent == candidate) break;
        candidate = parent;
    }
    if (ec || candidate.empty() || !std::filesystem::exists(candidate, ec) || ec) {
        error = "Cannot find an existing filesystem location for the catalog database.";
        return false;
    }
    candidate = std::filesystem::weakly_canonical(candidate, ec);
    if (ec) {
        error = "Cannot canonicalize catalog database location: " + ec.message();
        return false;
    }

#ifdef _WIN32
    const auto native = candidate.native();
    if (native.rfind(L"\\\\", 0) == 0) {
        error = "Catalog database paths on UNC/network shares are unsupported.";
        return false;
    }
    std::vector<wchar_t> volume(32768);
    if (!GetVolumePathNameW(WindowsLongPath(candidate).c_str(), volume.data(),
            static_cast<DWORD>(volume.size()))) {
        error = "Cannot identify the catalog database volume.";
        return false;
    }
    const auto driveType = GetDriveTypeW(volume.data());
    if (driveType != DRIVE_FIXED) {
        error = "Catalog database volume is remote or unclassified; only recognized local fixed disks are supported.";
        return false;
    }
    return true;
#elif defined(__linux__)
    const auto unescapeMountField = [](std::string value) {
        const std::pair<std::string_view, char> escapes[] = {
            { "\\040", ' ' }, { "\\011", '\t' }, { "\\012", '\n' }, { "\\134", '\\' }
        };
        for (const auto& [escape, replacement] : escapes) {
            std::size_t position = 0;
            while ((position = value.find(escape, position)) != std::string::npos) {
                value.replace(position, escape.size(), 1, replacement);
                ++position;
            }
        }
        return value;
    };
    std::ifstream mountInfo("/proc/self/mountinfo");
    if (!mountInfo) {
        error = "Cannot classify the catalog database filesystem from /proc/self/mountinfo.";
        return false;
    }
    const auto candidateText = candidate.generic_string();
    std::string selectedMount;
    std::string selectedType;
    std::string line;
    while (std::getline(mountInfo, line)) {
        std::istringstream fields(line);
        std::string id, parent, device, root, mountPoint, options;
        if (!(fields >> id >> parent >> device >> root >> mountPoint >> options)) continue;
        std::string field;
        while (fields >> field && field != "-") {}
        std::string type, source, superOptions;
        if (field != "-" || !(fields >> type >> source >> superOptions)) continue;
        mountPoint = unescapeMountField(std::move(mountPoint));
        const bool matches = candidateText == mountPoint ||
            (candidateText.size() > mountPoint.size() &&
                candidateText.compare(0, mountPoint.size(), mountPoint) == 0 &&
                (mountPoint == "/" || candidateText[mountPoint.size()] == '/'));
        if (matches && mountPoint.size() > selectedMount.size()) {
            selectedMount = std::move(mountPoint);
            selectedType = std::move(type);
        }
    }
    static const std::set<std::string> supportedLocalTypes{
        "ext2", "ext3", "ext4", "xfs", "btrfs", "f2fs", "zfs"
    };
    if (supportedLocalTypes.contains(selectedType)) return true;
    error = selectedType.empty()
        ? "Catalog database filesystem could not be classified; refusing the write."
        : "Catalog database filesystem '" + selectedType +
            "' is not in the supported local-filesystem allowlist.";
    return false;
#elif defined(__APPLE__)
    struct statfs* mounts = nullptr;
    const int count = getmntinfo(&mounts, MNT_NOWAIT);
    if (count <= 0 || mounts == nullptr) {
        error = "Cannot classify the catalog database filesystem.";
        return false;
    }
    const auto candidateText = candidate.string();
    std::string selectedMount;
    std::string selectedType;
    for (int index = 0; index < count; ++index) {
        const std::string mountPoint(mounts[index].f_mntonname);
        const bool matches = candidateText == mountPoint ||
            (candidateText.size() > mountPoint.size() &&
                candidateText.compare(0, mountPoint.size(), mountPoint) == 0 &&
                (mountPoint == "/" || candidateText[mountPoint.size()] == '/'));
        if (matches && mountPoint.size() > selectedMount.size()) {
            selectedMount = mountPoint;
            selectedType = mounts[index].f_fstypename;
        }
    }
    if (selectedType == "apfs" || selectedType == "hfs" || selectedType == "ufs") return true;
    error = selectedType.empty()
        ? "Catalog database filesystem could not be classified; refusing the write."
        : "Catalog database filesystem '" + selectedType +
            "' is not in the supported local-filesystem allowlist.";
    return false;
#else
    error = "Catalog database filesystem classification is unavailable on this platform.";
    return false;
#endif
}

std::filesystem::path ExecutableDirectory()
{
#ifdef _WIN32
    std::vector<wchar_t> buffer(MAX_PATH);
    for (;;) {
        const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0) return {};
        if (length < buffer.size()) {
            return std::filesystem::path(std::wstring(buffer.data(), length)).parent_path();
        }
        if (buffer.size() >= 32768) return {};
        buffer.resize(buffer.size() * 2);
    }
#elif defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::vector<char> buffer(size + 1, '\0');
    if (_NSGetExecutablePath(buffer.data(), &size) != 0) return {};
    std::error_code ec;
    const auto resolved = std::filesystem::weakly_canonical(buffer.data(), ec);
    return ec ? std::filesystem::path(buffer.data()).parent_path() : resolved.parent_path();
#else
    std::error_code ec;
    const auto executable = std::filesystem::read_symlink("/proc/self/exe", ec);
    return ec ? std::filesystem::path{} : executable.parent_path();
#endif
}

bool WriteNewTextFile(const std::filesystem::path& path, std::string_view content,
    std::error_code& error)
{
    error.clear();
#ifdef _WIN32
    const HANDLE file = CreateFileW(WindowsLongPath(path).c_str(), GENERIC_WRITE, FILE_SHARE_READ,
        nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        error = std::error_code(static_cast<int>(GetLastError()), std::system_category());
        return false;
    }
    std::size_t offset = 0;
    while (offset < content.size()) {
        const auto chunk = static_cast<DWORD>((std::min)(content.size() - offset, std::size_t{ 1024 * 1024 }));
        DWORD written = 0;
        if (!WriteFile(file, content.data() + offset, chunk, &written, nullptr)) {
            error = std::error_code(static_cast<int>(GetLastError()), std::system_category());
            break;
        }
        if (written == 0) {
            error = std::make_error_code(std::errc::io_error);
            break;
        }
        offset += written;
    }
    if (!CloseHandle(file) && !error) {
        error = std::error_code(static_cast<int>(GetLastError()), std::system_category());
    }
#else
    const int file = open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (file < 0) {
        error = std::error_code(errno, std::generic_category());
        return false;
    }
    std::size_t offset = 0;
    while (offset < content.size()) {
        const auto chunk = (std::min)(content.size() - offset, std::size_t{ 1024 * 1024 });
        const auto written = write(file, content.data() + offset, chunk);
        if (written < 0) {
            if (errno == EINTR) continue;
            error = std::error_code(errno, std::generic_category());
            break;
        }
        if (written == 0) {
            error = std::make_error_code(std::errc::io_error);
            break;
        }
        offset += static_cast<std::size_t>(written);
    }
    if (close(file) != 0 && !error) {
        error = std::error_code(errno, std::generic_category());
    }
#endif
    return !error;
}

namespace
{
std::recursive_mutex& currentDirectoryMutex()
{
    static std::recursive_mutex mutex;
    return mutex;
}

bool samePathComponent(const std::filesystem::path& left,
    const std::filesystem::path& right)
{
#ifdef _WIN32
    const auto& leftValue = left.native();
    const auto& rightValue = right.native();
    return CompareStringOrdinal(leftValue.c_str(), static_cast<int>(leftValue.size()),
        rightValue.c_str(), static_cast<int>(rightValue.size()), TRUE) == CSTR_EQUAL;
#else
    return left == right;
#endif
}

std::filesystem::path normalizedWindowsPath(const std::filesystem::path& path)
{
#ifdef _WIN32
    const std::wstring value = path.native();
    if (value.rfind(L"\\\\?\\UNC\\", 0) == 0) {
        std::wstring uncPath = L"\\\\";
        uncPath += value.substr(8);
        return std::filesystem::path(uncPath);
    }
    if (value.rfind(L"\\\\?\\", 0) == 0) {
        return std::filesystem::path(value.substr(4));
    }
#endif
    return path;
}

bool isSameOrChildPath(const std::filesystem::path& candidate,
    const std::filesystem::path& base)
{
    const auto normalizedCandidate = normalizedWindowsPath(candidate);
    const auto normalizedBase = normalizedWindowsPath(base);
    auto candidatePart = normalizedCandidate.begin();
    for (auto basePart = normalizedBase.begin(); basePart != normalizedBase.end(); ++basePart, ++candidatePart) {
        if (candidatePart == normalizedCandidate.end() ||
            !samePathComponent(*candidatePart, *basePart)) {
            return false;
        }
    }
    return true;
}

bool samePath(const std::filesystem::path& left, const std::filesystem::path& right)
{
    return isSameOrChildPath(left, right) && isSameOrChildPath(right, left);
}

#ifdef _WIN32
std::wstring extendedWindowsPath(const std::filesystem::path& path)
{
    const std::wstring value = std::filesystem::absolute(path).lexically_normal().native();
    if (value.rfind(L"\\\\?\\", 0) == 0) return value;
    if (value.rfind(L"\\\\", 0) == 0) {
        return std::wstring(L"\\\\?\\UNC\\") + value.substr(2);
    }
    return std::wstring(L"\\\\?\\") + value;
}

HANDLE openLockedDirectory(const std::filesystem::path& path, DWORD& error)
{
    const auto handle = CreateFileW(extendedWindowsPath(path).c_str(), FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        error = GetLastError();
        return INVALID_HANDLE_VALUE;
    }
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(handle, &info)) {
        error = GetLastError();
        CloseHandle(handle);
        return INVALID_HANDLE_VALUE;
    }
    if ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        error = ERROR_DIRECTORY;
        CloseHandle(handle);
        return INVALID_HANDLE_VALUE;
    }
    return handle;
}

bool canonicalPathFromHandle(HANDLE handle, std::filesystem::path& path, DWORD& error)
{
    std::wstring value(512, L'\0');
    for (;;) {
        const DWORD length = GetFinalPathNameByHandleW(
            handle, value.data(), static_cast<DWORD>(value.size()), FILE_NAME_NORMALIZED);
        if (length == 0) {
            error = GetLastError();
            return false;
        }
        if (length < value.size()) {
            value.resize(length);
            std::error_code ec;
            path = std::filesystem::weakly_canonical(std::filesystem::path(value), ec);
            if (ec) {
                error = static_cast<DWORD>(ec.value());
                return false;
            }
            return true;
        }
        value.resize(static_cast<std::size_t>(length) + 1);
    }
}
#endif
}

ScopedCurrentDirectory::ScopedCurrentDirectory() : _lock(currentDirectoryMutex())
{
}

ScopedCurrentDirectory::~ScopedCurrentDirectory()
{
    Restore();
}

bool ScopedCurrentDirectory::EnterValidatedDirectory(
    const std::filesystem::path& target,
    const std::filesystem::path& sourceRoot,
    bool createDirectories,
    bool* createdTargetDirectory, bool allowSourceAncestor)
{
    namespace fs = std::filesystem;
    if (createdTargetDirectory != nullptr) *createdTargetDirectory = false;
    if (_active) {
        spdlog::error("A scoped working directory is already active.");
        return false;
    }

    std::error_code ec;
    const fs::path absoluteTarget = fs::absolute(target, ec).lexically_normal();
    if (ec) {
        spdlog::error("Cannot resolve output directory '{}': {}",
            CommonUtils::path_to_utf8(target), ec.message());
        return false;
    }
    const fs::path canonicalSource = fs::weakly_canonical(sourceRoot, ec);
    if (ec) {
        spdlog::error("Cannot validate source directory '{}': {}",
            CommonUtils::path_to_utf8(sourceRoot), ec.message());
        return false;
    }

    fs::path anchor = absoluteTarget;
    while (!anchor.empty()) {
        const bool exists = fs::exists(anchor, ec);
        if (ec) {
            spdlog::error("Cannot inspect output directory '{}': {}",
                CommonUtils::path_to_utf8(anchor), ec.message());
            return false;
        }
        if (exists) {
            if (!fs::is_directory(anchor, ec) || ec) {
                spdlog::error("Output path component is not a directory: '{}'.",
                    CommonUtils::path_to_utf8(anchor));
                return false;
            }
            break;
        }
        const auto parent = anchor.parent_path();
        if (parent == anchor) break;
        anchor = parent;
    }
    if (anchor.empty()) {
        spdlog::error("Cannot find an existing directory above '{}'.",
            CommonUtils::path_to_utf8(target));
        return false;
    }

    const fs::path canonicalAnchor = fs::weakly_canonical(anchor, ec);
    if (ec) {
        spdlog::error("Cannot validate output anchor '{}': {}",
            CommonUtils::path_to_utf8(anchor), ec.message());
        return false;
    }

    const fs::path relativeTarget = absoluteTarget.lexically_relative(anchor);
    if (relativeTarget.empty() && absoluteTarget != anchor) {
        spdlog::error("Cannot anchor output directory '{}'.", CommonUtils::path_to_utf8(target));
        return false;
    }
    std::vector<fs::path> components;
    fs::path prefix;
    fs::path expectedBase = canonicalAnchor;
    std::vector<fs::path> expectedPrefixes;
    for (const auto& component : relativeTarget) {
        if (component == "." || component.empty()) continue;
        if (component == ".." || component.has_root_path()) {
            spdlog::error("Output directory is not below its safe anchor: '{}'.",
                CommonUtils::path_to_utf8(target));
            return false;
        }
        components.push_back(component);
        prefix /= component;
        const auto configuredPrefix = anchor / prefix;
        const bool prefixExists = fs::exists(configuredPrefix, ec);
        if (ec) {
            spdlog::error("Cannot inspect output path component '{}': {}",
                CommonUtils::path_to_utf8(configuredPrefix), ec.message());
            return false;
        }
        const auto expected = prefixExists
            ? fs::weakly_canonical(configuredPrefix, ec)
            : (expectedBase / component).lexically_normal();
        if (ec) {
            spdlog::error("Cannot validate output path component '{}': {}",
                CommonUtils::path_to_utf8(configuredPrefix), ec.message());
            return false;
        }
        expectedBase = expected;
        if (isSameOrChildPath(expected, canonicalSource)) {
            spdlog::error("Output path component overlaps the source library: '{}'.",
                CommonUtils::path_to_utf8(anchor / prefix));
            return false;
        }
        expectedPrefixes.push_back(expected);
    }
    const fs::path canonicalTarget = components.empty() ? canonicalAnchor : expectedPrefixes.back();
    if (isSameOrChildPath(canonicalTarget, canonicalSource) ||
        ((!allowSourceAncestor || createDirectories) && isSameOrChildPath(canonicalSource, canonicalTarget))) {
        spdlog::error("Output directory overlaps the source library: '{}'.",
            CommonUtils::path_to_utf8(target));
        return false;
    }
    if (components.empty()) {
        expectedPrefixes.push_back(canonicalTarget);
    }

#ifdef _WIN32
    constexpr std::size_t longPathFallbackMargin = 64;
    if (normalizedWindowsPath(absoluteTarget).native().size() >= MAX_PATH - longPathFallbackMargin) {
        fs::path shortAnchor = anchor;
        while (!shortAnchor.empty() &&
            normalizedWindowsPath(shortAnchor).native().size() >= MAX_PATH - longPathFallbackMargin) {
            const auto parent = shortAnchor.parent_path();
            if (parent == shortAnchor) break;
            shortAnchor = parent;
        }
        if (shortAnchor.empty() ||
            normalizedWindowsPath(shortAnchor).native().size() >= MAX_PATH - longPathFallbackMargin) {
            spdlog::error("Cannot find a short working-directory anchor for '{}'.",
                CommonUtils::path_to_utf8(target));
            return false;
        }
        const auto relativeToShortAnchor = absoluteTarget.lexically_relative(shortAnchor);
        if (relativeToShortAnchor.empty() ||
            *relativeToShortAnchor.begin() == "..") {
            spdlog::error("Cannot anchor long output directory '{}'.",
                CommonUtils::path_to_utf8(target));
            return false;
        }

        _previousPath = fs::current_path(ec);
        if (ec) {
            spdlog::error("Cannot save the current directory: {}", ec.message());
            return false;
        }
        _saved = true;
        _longPathFallback = true;
        _targetPath = absoluteTarget;
        _canonicalTarget = canonicalTarget;

        std::error_code anchorError;
        const auto canonicalShortAnchor = fs::weakly_canonical(shortAnchor, anchorError);
        const auto canonicalPrevious = anchorError
            ? fs::path{} : fs::weakly_canonical(_previousPath, anchorError);
        const bool currentDirectoryProtectsAnchor = !anchorError &&
            isSameOrChildPath(canonicalPrevious, canonicalShortAnchor);
        if (anchorError || isSameOrChildPath(canonicalShortAnchor, canonicalSource)) {
            Restore();
            return false;
        }

        const auto lockAndValidate = [&](const fs::path& directory, const fs::path& expected) {
            DWORD lockError = ERROR_SUCCESS;
            HANDLE handle = openLockedDirectory(directory, lockError);
            if (handle == INVALID_HANDLE_VALUE) {
                spdlog::error("Cannot lock output directory '{}': {}",
                    CommonUtils::path_to_utf8(directory),
                    std::error_code(static_cast<int>(lockError), std::system_category()).message());
                return false;
            }
            fs::path actual;
            DWORD pathError = ERROR_SUCCESS;
            if (!canonicalPathFromHandle(handle, actual, pathError)) {
                spdlog::error("Cannot resolve locked output directory '{}': {}",
                    CommonUtils::path_to_utf8(directory),
                    std::error_code(static_cast<int>(pathError), std::system_category()).message());
                CloseHandle(handle);
                return false;
            }
            if (!samePath(actual, expected) ||
                isSameOrChildPath(actual, canonicalSource)) {
                spdlog::error("Output directory changed or overlaps the source library: '{}'.",
                    CommonUtils::path_to_utf8(directory));
                CloseHandle(handle);
                return false;
            }
            _lockedDirectories.push_back(handle);
            return true;
        };

        if (!currentDirectoryProtectsAnchor &&
            !SetCurrentDirectoryW(normalizedWindowsPath(shortAnchor).c_str())) {
            const DWORD changeError = GetLastError();
            spdlog::error("Cannot enter short output anchor '{}': {}",
                CommonUtils::path_to_utf8(shortAnchor),
                std::error_code(static_cast<int>(changeError), std::system_category()).message());
            Restore();
            return false;
        }
        std::error_code currentDirectoryError;
        const auto enteredAnchor = fs::weakly_canonical(fs::current_path(currentDirectoryError),
            currentDirectoryError);
        if (currentDirectoryError || !isSameOrChildPath(enteredAnchor, canonicalShortAnchor) ||
            isSameOrChildPath(enteredAnchor, canonicalSource)) {
            spdlog::error("Short output anchor changed while entering '{}'.",
                CommonUtils::path_to_utf8(shortAnchor));
            Restore();
            return false;
        }
        _active = true;

        fs::path currentPath = shortAnchor;
        fs::path expectedPath = canonicalShortAnchor;
        bool targetCreated = false;
        for (const auto& component : relativeToShortAnchor) {
            if (component == "." || component.empty()) continue;
            if (component == ".." || component.has_root_path()) {
                spdlog::error("Long output path escaped its short anchor: '{}'.",
                    CommonUtils::path_to_utf8(target));
                Restore();
                return false;
            }
            currentPath /= component;
            const auto apiPath = extendedWindowsPath(currentPath);
            DWORD attributes = GetFileAttributesW(apiPath.c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES) {
                const DWORD inspectError = GetLastError();
                if (inspectError != ERROR_FILE_NOT_FOUND && inspectError != ERROR_PATH_NOT_FOUND) {
                    spdlog::error("Cannot inspect output path component '{}': {}",
                        CommonUtils::path_to_utf8(currentPath),
                        std::error_code(static_cast<int>(inspectError), std::system_category()).message());
                    Restore();
                    return false;
                }
                expectedPath = (expectedPath / component).lexically_normal();
                if (!createDirectories) {
                    spdlog::error("Output directory does not exist: '{}'.",
                        CommonUtils::path_to_utf8(currentPath));
                    Restore();
                    return false;
                }
                if (CreateDirectoryW(apiPath.c_str(), nullptr)) {
                    targetCreated = samePath(currentPath, absoluteTarget);
                }
                else {
                    const DWORD createError = GetLastError();
                    if (createError != ERROR_ALREADY_EXISTS) {
                        spdlog::error("Cannot create output directory '{}': {}",
                            CommonUtils::path_to_utf8(currentPath),
                            std::error_code(static_cast<int>(createError), std::system_category()).message());
                        Restore();
                        return false;
                    }
                }
                attributes = GetFileAttributesW(apiPath.c_str());
            }
            else {
                expectedPath = fs::weakly_canonical(currentPath, ec);
                if (ec) {
                    spdlog::error("Cannot resolve existing output directory '{}': {}",
                        CommonUtils::path_to_utf8(currentPath), ec.message());
                    Restore();
                    return false;
                }
            }
            const DWORD attributesError =
                attributes == INVALID_FILE_ATTRIBUTES ? GetLastError() : ERROR_SUCCESS;
            if (attributes == INVALID_FILE_ATTRIBUTES ||
                (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
                !lockAndValidate(currentPath, expectedPath)) {
                if (attributes == INVALID_FILE_ATTRIBUTES) {
                    spdlog::error("Cannot inspect output directory '{}': {}",
                        CommonUtils::path_to_utf8(currentPath),
                        std::error_code(static_cast<int>(attributesError), std::system_category()).message());
                }
                else if ((attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                    spdlog::error("Output path component is not a directory: '{}'.",
                        CommonUtils::path_to_utf8(currentPath));
                }
                Restore();
                return false;
            }
        }
        if (_lockedDirectories.empty() ||
            !samePath(currentPath, absoluteTarget) ||
            !samePath(_canonicalTarget, expectedPath)) {
            spdlog::error("Long output directory changed during validation: '{}'.",
                CommonUtils::path_to_utf8(target));
            Restore();
            return false;
        }
        if (createdTargetDirectory != nullptr) *createdTargetDirectory = targetCreated;
        return true;
    }
#endif

    _previousPath = fs::current_path(ec);
    if (ec) {
        spdlog::error("Cannot save the current directory: {}", ec.message());
        return false;
    }
#ifndef _WIN32
    _previousDirectory = open(".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (_previousDirectory == -1) {
        spdlog::error("Cannot retain the current directory: {}",
            std::error_code(errno, std::generic_category()).message());
        _previousPath.clear();
        return false;
    }
#endif
    _saved = true;
    // Legacy launchers (including Chocolatey shims) reject an extended-prefix working directory.
    fs::current_path(normalizedWindowsPath(anchor), ec);
    if (ec) {
        spdlog::error("Cannot enter safe output anchor '{}': {}",
            CommonUtils::path_to_utf8(anchor), ec.message());
        Restore();
        return false;
    }
    const auto enteredAnchor = fs::weakly_canonical(fs::current_path(ec), ec);
    if (ec || !samePath(enteredAnchor, canonicalAnchor) ||
        isSameOrChildPath(canonicalAnchor, canonicalSource)) {
        spdlog::error("Output anchor changed during validation: '{}'.",
            CommonUtils::path_to_utf8(anchor));
        Restore();
        return false;
    }
    _active = true;

    for (std::size_t i = 0; i < components.size(); ++i) {
        const auto& component = components[i];
        const bool exists = fs::exists(component, ec);
        if (ec) {
            spdlog::error("Cannot inspect output path component '{}': {}",
                CommonUtils::path_to_utf8(component), ec.message());
            Restore();
            return false;
        }
        if (!exists) {
            if (!createDirectories || !fs::create_directory(component, ec) || ec) {
                spdlog::error("Cannot create output directory '{}': {}",
                    CommonUtils::path_to_utf8(component),
                    ec ? ec.message() : "directory creation was not requested");
                Restore();
                return false;
            }
            if (createdTargetDirectory != nullptr && i + 1 == components.size()) {
                *createdTargetDirectory = true;
            }
        }
        else if (!fs::is_directory(component, ec) || ec) {
            spdlog::error("Output path component is not a directory: '{}'.",
                CommonUtils::path_to_utf8(component));
            Restore();
            return false;
        }
        fs::current_path(component, ec);
        if (ec) {
            spdlog::error("Cannot enter output path component '{}': {}",
                CommonUtils::path_to_utf8(component), ec.message());
            Restore();
            return false;
        }
        const auto current = fs::weakly_canonical(fs::current_path(ec), ec);
        if (ec || !samePath(current, expectedPrefixes[i]) ||
            isSameOrChildPath(current, canonicalSource)) {
            spdlog::error("Output directory changed during validation: '{}'.",
                CommonUtils::path_to_utf8(absoluteTarget));
            Restore();
            return false;
        }
    }
    if (components.empty()) {
        const auto current = fs::weakly_canonical(fs::current_path(ec), ec);
        if (ec || !samePath(current, canonicalTarget) || isSameOrChildPath(current, canonicalSource)) {
            spdlog::error("Output directory changed during validation: '{}'.",
                CommonUtils::path_to_utf8(absoluteTarget));
            Restore();
            return false;
        }
    }
    _targetPath = absoluteTarget;
    _canonicalTarget = canonicalTarget;
    return true;
}

std::filesystem::path ScopedCurrentDirectory::ResolvePath(const std::filesystem::path& path) const
{
#ifdef _WIN32
    if (_longPathFallback && !path.is_absolute()) {
        return extendedWindowsPath(_targetPath / path);
    }
#endif
    return path;
}

bool ScopedCurrentDirectory::IsAnchored(const std::filesystem::path& target) const
{
    if (!_active) return false;
#ifdef _WIN32
    if (_longPathFallback) {
        std::error_code ec;
        const auto canonical = std::filesystem::weakly_canonical(target, ec);
        return !ec && !_lockedDirectories.empty() &&
            samePath(canonical, _canonicalTarget);
    }
#endif
    std::error_code ec;
    return std::filesystem::equivalent(".", target, ec) && !ec;
}

bool ScopedCurrentDirectory::Restore()
{
    if (!_saved) return true;
    bool restored = false;
    std::error_code error;
#ifdef _WIN32
    restored = SetCurrentDirectoryW(normalizedWindowsPath(_previousPath).c_str()) != 0;
    if (!restored) error = std::error_code(static_cast<int>(GetLastError()), std::system_category());
#else
    restored = fchdir(_previousDirectory) == 0;
    if (!restored) error = std::error_code(errno, std::generic_category());
#endif
    if (!restored) {
        spdlog::error("Cannot restore the original working directory '{}': {}",
            CommonUtils::path_to_utf8(_previousPath), error.message());
        return false;
    }
#ifdef _WIN32
    for (void* lockedDirectory : _lockedDirectories) {
        CloseHandle(static_cast<HANDLE>(lockedDirectory));
    }
    _lockedDirectories.clear();
#endif
#ifndef _WIN32
    close(_previousDirectory);
    _previousDirectory = -1;
#endif
    _saved = false;
    _active = false;
    _longPathFallback = false;
    _previousPath.clear();
    _targetPath.clear();
    _canonicalTarget.clear();
    return restored;
}

#ifdef _WIN32
    std::wstring WindowsLongPath(const std::filesystem::path& path, bool forceExtended) {
        if (forceExtended) {
            return extendedWindowsPath(path);
        }
        const std::wstring normalized = path.lexically_normal().native();
        if (normalized.rfind(L"\\\\?\\", 0) == 0) {
            return normalized;
        }

        std::wstring value = std::filesystem::absolute(path).lexically_normal().native();
        constexpr std::size_t windowsDirectoryPathLimit = MAX_PATH - 12;
        if (value.size() < windowsDirectoryPathLimit) {
            return value;
        }
        if (value.rfind(L"\\\\", 0) == 0) {
            return std::wstring(L"\\\\?\\UNC\\") + value.substr(2);
        }
        return std::wstring(L"\\\\?\\") + value;
    }
#endif

    bool IsLinkOrReparsePoint(const std::filesystem::path& path)
    {
#ifdef _WIN32
        const DWORD attributes = GetFileAttributesW(WindowsLongPath(path).c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) {
            throw std::filesystem::filesystem_error("Cannot inspect path for links", path,
                std::error_code(static_cast<int>(GetLastError()), std::system_category()));
        }
        return (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
        std::error_code error;
        const auto status = std::filesystem::symlink_status(path, error);
        if (error) {
            throw std::filesystem::filesystem_error("Cannot inspect path for links", path, error);
        }
        return std::filesystem::is_symlink(status);
#endif
    }

    std::string wstringToUtf8_ver2(const std::wstring& wstr) {
#ifdef _WIN32
        if (wstr.empty()) return {};

        const int size_needed = WideCharToMultiByte(
            CP_UTF8, WC_ERR_INVALID_CHARS, wstr.data(), static_cast<int>(wstr.size()),
            nullptr, 0, nullptr, nullptr);
        if (size_needed == 0) {
            throw std::runtime_error("Failed to convert UTF-16 string to UTF-8.");
        }
        std::string utf8Str(size_needed, 0);
        if (WideCharToMultiByte(
                CP_UTF8, WC_ERR_INVALID_CHARS, wstr.data(), static_cast<int>(wstr.size()),
                utf8Str.data(), size_needed, nullptr, nullptr) == 0) {
            throw std::runtime_error("Failed to convert UTF-16 string to UTF-8.");
        }

        return utf8Str;
#else
        std::wstring_convert<std::codecvt_utf8<wchar_t>> converter;
        return converter.to_bytes(wstr);
#endif
    }

    std::string WideToUTF8(const std::wstring& wstr) {
        return wstringToUtf8_ver2(wstr);
    }

    void OpenDirectoryInExplorer(std::wstring dirName)
    {
        OpenDirectory(std::filesystem::path(dirName));
    }



    void OpenDirectory(const std::filesystem::path& path) {
#ifdef _WIN32
        std::wstring wPath = path.wstring();
        HINSTANCE result = ShellExecuteW(
            nullptr, L"open", wPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL
        );
        if (reinterpret_cast<intptr_t>(result) <= 32) {
            throw std::runtime_error("Failed to open directory on Windows: " + CommonUtils::path_to_utf8(path));
        }
#else
        const auto utf8Path = path.u8string();
        const std::string nativePath(reinterpret_cast<const char*>(utf8Path.data()), utf8Path.size());
#ifdef __APPLE__
        constexpr const char* opener = "open";
#else
        constexpr const char* opener = "xdg-open";
#endif
        const pid_t child = fork();
        if (child == -1) {
            throw std::runtime_error("Failed to launch directory opener for: " + nativePath);
        }
        if (child == 0) {
            execlp(opener, opener, nativePath.c_str(), static_cast<char*>(nullptr));
            _exit(127);
        }
        int status = 0;
        while (waitpid(child, &status, 0) == -1) {
            if (errno != EINTR) {
                throw std::runtime_error("Failed while waiting for directory opener: " + nativePath);
            }
        }
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            throw std::runtime_error("Failed to open directory: " + nativePath);
        }
#endif
    }


    int waitForKeyPress(std::string message) {
        int ret = 0;

        if (!message.empty())
        {
            std::cout << message << std::flush;
        }

#ifdef _WIN32
        ret = _getch(); // Windows: Use _getch for non-blocking key press
#else
        struct termios oldt, newt;
        // Get current terminal settings
        if (tcgetattr(STDIN_FILENO, &oldt) != 0) {
            fprintf(stderr, "Error: Failed to get terminal attributes\n");
            return -1;
        }
        newt = oldt;
        // Disable canonical mode and echo
        newt.c_lflag &= ~(ICANON | ECHO);
        if (tcsetattr(STDIN_FILENO, TCSANOW, &newt) != 0) {
            fprintf(stderr, "Error: Failed to set terminal attributes\n");
            return -1;
        }
        getchar(); // Wait for a single key press
        // Restore original terminal settings
        if (tcsetattr(STDIN_FILENO, TCSANOW, &oldt) != 0) {
            fprintf(stderr, "Error: Failed to restore terminal attributes\n");
        }
#endif
        if (!message.empty())
        {
            ClearConsoleLine(message.size());
        }
        return ret;
    }

    bool IsStdoutInteractive() {
#ifdef _WIN32
        HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
        DWORD mode = 0;
        return output != nullptr && output != INVALID_HANDLE_VALUE && GetConsoleMode(output, &mode);
#else
        return isatty(STDOUT_FILENO) != 0;
#endif
    }

    bool IsStdinInteractive() {
#ifdef _WIN32
        HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
        DWORD mode = 0;
        return input != nullptr && input != INVALID_HANDLE_VALUE && GetConsoleMode(input, &mode);
#else
        return isatty(STDIN_FILENO) != 0;
#endif
    }

    bool ReadUtf8Line(std::istream& input, std::string& line) {
#ifdef _WIN32
        if (&input == &std::cin && IsStdinInteractive()) {
            constexpr std::size_t maxPathCharacters = 32767;
            // Cooked console input is limited by the first read's buffer, including CR/LF.
            std::vector<wchar_t> buffer(maxPathCharacters + 3);
            std::wstring wide;
            for (;;) {
                DWORD count = 0;
                if (!ReadConsoleW(GetStdHandle(STD_INPUT_HANDLE), buffer.data(),
                        static_cast<DWORD>(buffer.size()), &count, nullptr)) {
                    const auto error = GetLastError();
                    if (error == ERROR_HANDLE_EOF || error == ERROR_BROKEN_PIPE) return false;
                    throw std::system_error(static_cast<int>(error), std::system_category(),
                        "Cannot read console input");
                }
                if (count == 0) return false;
                if (wide.size() + count > maxPathCharacters + 2) {
                    throw std::length_error("Console input exceeds the maximum supported path length.");
                }
                wide.append(buffer.data(), count);
                if (wide.back() == L'\n') break;
            }
            wide.pop_back();
            if (!wide.empty() && wide.back() == L'\r') wide.pop_back();
            if (wide == L"\x1a") return false;
            line = WideToUTF8(wide);
            return true;
        }
#endif
        if (std::getline(input, line)) return true;
        if (input.bad() || !input.eof()) {
            throw std::ios_base::failure("Cannot read setup input");
        }
        return false;
    }

    std::size_t ConsoleWidth() {
#ifdef _WIN32
        CONSOLE_SCREEN_BUFFER_INFO info{};
        if (GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &info)) {
            const auto width = info.srWindow.Right - info.srWindow.Left + 1;
            if (width > 0) return static_cast<std::size_t>(width);
        }
#else
        winsize size{};
        if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) == 0 && size.ws_col > 0) {
            return size.ws_col;
        }
#endif
        return 80;
    }

    bool EnableVirtualTerminal() {
        if (!IsStdoutInteractive()) return false;
#ifdef _WIN32
        HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
        DWORD mode = 0;
        if (output == nullptr || output == INVALID_HANDLE_VALUE || !GetConsoleMode(output, &mode)) return false;
        if (mode & ENABLE_VIRTUAL_TERMINAL_PROCESSING) return true;
        return SetConsoleMode(output, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING) != 0;
#else
        const char* term = std::getenv("TERM");
        return term == nullptr || std::string(term) != "dumb";
#endif
    }

    bool EnableConsoleColors() {
        if (!IsStdoutInteractive()) return false;
#ifdef _WIN32
        wchar_t noColor[2]{};
        if (GetEnvironmentVariableW(L"NO_COLOR", noColor, 2) > 0) return false;
#else
        const char* noColor = std::getenv("NO_COLOR");
        if (noColor != nullptr && *noColor != '\0') return false;
#endif
        return EnableVirtualTerminal();
    }

    void ClearConsoleLine(std::size_t lastLength) {
        if (EnableVirtualTerminal()) {
            std::cout << "\33[2K\r" << std::flush;
            return;
        }
        std::cout << '\r' << std::string(lastLength, ' ') << '\r' << std::flush;
    }
}
