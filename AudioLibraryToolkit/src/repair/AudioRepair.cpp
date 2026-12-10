#include "AudioRepair.h"

#include "BoundedTaskRunner.h"
#include "CommonUtils.h"
#include "DecodeAnalyzer.h"
#include "MediaConversionTask.h"
#include "PlatformUtils.h"
#include "PreservationAudit.h"
#include "RepairRules.h"
#include "RunLogging.h"

#include "rapidjson/stringbuffer.h"
#include "rapidjson/writer.h"
#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <cerrno>
#include <fstream>
#include <iterator>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <system_error>
#include <thread>

#ifdef _WIN32
#include <process.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace
{
namespace fs = std::filesystem;

using FixList = std::vector<std::pair<std::string, std::size_t>>;
constexpr auto reportName = "repair-report.json";
constexpr auto summaryName = "repair-summary.html";
constexpr auto markerName = ".repair-in-progress";

class RepairProgress : public RunLogging::PhaseProgress
{
public:
    RepairProgress(std::string phase, std::optional<std::size_t> total = std::nullopt,
        std::string unit = "files")
        : PhaseProgress("Repair " + phase, total, std::move(unit), "",
            phase == "discovery" ? "repair.discovery" : phase == "planning" ? "repair.planning" :
            phase == "installation" ? "repair.installation" : phase == "finalization" ? "repair.finalization" :
            "repair.inspection")
    {
    }
};

std::string utf8(const fs::path& path)
{
    return CommonUtils::path_to_utf8(path);
}

FixList fixesOf(const RepairRules::Analysis& analysis)
{
    FixList fixes;
    for (const auto& finding : analysis.findings) {
        if (finding.fix) fixes.emplace_back(finding.rule, finding.count);
    }
    return fixes;
}

std::string describeFixes(const FixList& fixes)
{
    std::string result;
    for (const auto& [rule, count] : fixes) {
        if (!result.empty()) result += ", ";
        result += rule + " x" + std::to_string(count);
    }
    return result;
}

std::atomic_uint64_t temporarySequence{ 0 };

fs::path temporaryPath(const fs::path& target)
{
    const auto timestamp = std::chrono::steady_clock::now().time_since_epoch().count();
#ifdef _WIN32
    const auto processId = _getpid();
#else
    const auto processId = getpid();
#endif
    return target.parent_path() / (".afc-repair-" + std::to_string(processId) + "-" +
        std::to_string(timestamp) + "-" + std::to_string(++temporarySequence) + ".tmp");
}

bool samePathComponent(const fs::path& left, const fs::path& right)
{
#ifdef _WIN32
    const auto& a = left.native();
    const auto& b = right.native();
    return CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()),
        b.c_str(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
#else
    return left == right;
#endif
}

bool isMissingPathError(const std::error_code& error)
{
    return error == std::errc::no_such_file_or_directory || error == std::errc::not_a_directory;
}

bool isSameOrChildPath(const fs::path& candidate, const fs::path& base)
{
    auto candidatePart = candidate.begin();
    for (auto basePart = base.begin(); basePart != base.end(); ++basePart, ++candidatePart) {
        if (candidatePart == candidate.end() || !samePathComponent(*candidatePart, *basePart)) {
            return false;
        }
    }
    return true;
}

bool validateOutputDirectoryChain(const fs::path& root, const fs::path& relative,
    const fs::path& sourceRoot, bool create)
{
    std::error_code ec;
    const auto canonicalRoot = fs::weakly_canonical(root, ec);
    if (ec) {
        spdlog::error("Cannot resolve repair output root '{}': {}", utf8(root), ec.message());
        return false;
    }
    fs::path current = root;
    fs::path prefix;
    for (const auto& component : relative) {
        if (component == "." || component.empty()) continue;
        if (component == ".." || component.has_root_path()) {
            spdlog::error("Repair destination escaped its output directory: '{}'.", utf8(relative));
            return false;
        }
        prefix /= component;
        current /= component;
        auto status = fs::symlink_status(current, ec);
        if (isMissingPathError(ec)) {
            ec.clear();
            status = fs::file_status(fs::file_type::not_found);
        }
        if (ec) {
            spdlog::error("Cannot inspect repair output directory '{}': {}", utf8(current), ec.message());
            return false;
        }
        if (status.type() != fs::file_type::not_found &&
            PlatformUtils::IsLinkOrReparsePoint(current)) {
            spdlog::error("Repair output contains a redirected or unverifiable directory component: '{}'.",
                utf8(current));
            return false;
        }
        if (status.type() == fs::file_type::not_found) {
            if (!create) continue;
            if (!fs::create_directory(current, ec) && ec) {
                spdlog::error("Cannot create repair output directory '{}': {}", utf8(current), ec.message());
                return false;
            }
            ec.clear();
            status = fs::symlink_status(current, ec);
            if (ec || PlatformUtils::IsLinkOrReparsePoint(current) || !fs::is_directory(status)) {
                spdlog::error("Repair output directory changed while it was being created: '{}'.", utf8(current));
                return false;
            }
        }
        const auto canonical = fs::weakly_canonical(current, ec);
        const auto expected = (canonicalRoot / prefix).lexically_normal();
        if (ec || isSameOrChildPath(canonical, sourceRoot) ||
            !isSameOrChildPath(canonical, expected) || !isSameOrChildPath(expected, canonical)) {
            spdlog::error("Repair output contains a redirected or unverifiable directory component: '{}'.", utf8(current));
            return false;
        }
        if (!fs::is_directory(status)) {
            spdlog::error("Repair output path component is not a directory: '{}'.", utf8(current));
            return false;
        }
    }
    return true;
}

bool samePath(const fs::path& left, const fs::path& right)
{
    return isSameOrChildPath(left, right) && isSameOrChildPath(right, left);
}

fs::path normalizedPath(fs::path path)
{
#ifdef _WIN32
    auto value = path.native();
    if (value.rfind(L"\\\\?\\UNC\\", 0) == 0) {
        return fs::path(L"\\\\" + value.substr(8));
    }
    if (value.rfind(L"\\\\?\\", 0) == 0) {
        return fs::path(value.substr(4));
    }
#endif
    return path;
}

struct SafeOutputDirectoryHandle
{
    fs::path relative;
#ifdef _WIN32
    HANDLE handle{ INVALID_HANDLE_VALUE };
    ~SafeOutputDirectoryHandle()
    {
        if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
    }
#else
    int descriptor{ -1 };
    ~SafeOutputDirectoryHandle()
    {
        if (descriptor >= 0) ::close(descriptor);
    }
#endif
};

class SafeOutputTree;

class SafeOutputFile
{
public:
    SafeOutputFile(SafeOutputTree& tree, std::shared_ptr<SafeOutputDirectoryHandle> parent,
        fs::path name);
    ~SafeOutputFile();
    SafeOutputFile(const SafeOutputFile&) = delete;
    SafeOutputFile& operator=(const SafeOutputFile&) = delete;

    void Write(const char* data, std::size_t size);
    void CopyFrom(const fs::path& source);
    void Flush();
    fs::path VerificationPath() const;
    bool Install(const fs::path& targetName, bool overwrite);

private:
    void RemoveTemporary() noexcept;

    SafeOutputTree& _tree;
    std::shared_ptr<SafeOutputDirectoryHandle> _parent;
    fs::path _name;
    bool _installed{ false };
#ifdef _WIN32
    HANDLE _handle{ INVALID_HANDLE_VALUE };
    BY_HANDLE_FILE_INFORMATION _identity{};
    HANDLE _verifyHandle{ INVALID_HANDLE_VALUE };
#else
    int _descriptor{ -1 };
    dev_t _device{};
    ino_t _inode{};
#endif
};

#ifdef _WIN32
BY_HANDLE_FILE_INFORMATION verifyOutputIdentity(HANDLE handle,
    const BY_HANDLE_FILE_INFORMATION& expected, const fs::path& path, bool checkWriteTime)
{
    BY_HANDLE_FILE_INFORMATION actual{};
    if (!GetFileInformationByHandle(handle, &actual)) {
        throw fs::filesystem_error("Cannot inspect repair output identity", path,
            std::error_code(static_cast<int>(GetLastError()), std::system_category()));
    }
    const char* mismatch = nullptr;
    if ((actual.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0) {
        mismatch = "not a regular non-reparse file";
    }
    else if (actual.dwVolumeSerialNumber != expected.dwVolumeSerialNumber ||
        actual.nFileIndexHigh != expected.nFileIndexHigh || actual.nFileIndexLow != expected.nFileIndexLow) {
        mismatch = "file identity changed";
    }
    else if (actual.nFileSizeHigh != expected.nFileSizeHigh || actual.nFileSizeLow != expected.nFileSizeLow) {
        mismatch = "file size changed";
    }
    else if (checkWriteTime &&
        (actual.ftLastWriteTime.dwHighDateTime != expected.ftLastWriteTime.dwHighDateTime ||
         actual.ftLastWriteTime.dwLowDateTime != expected.ftLastWriteTime.dwLowDateTime)) {
        mismatch = "last-write timestamp changed";
    }
    if (mismatch) {
        throw std::runtime_error("Repair output changed: " + std::string(mismatch) + ": " + utf8(path));
    }
    return actual;
}
#endif

class SafeOutputTree
{
public:
    SafeOutputTree(fs::path root, fs::path sourceRoot)
        : _root(std::move(root))
    {
        std::error_code error;
        _canonicalRoot = fs::weakly_canonical(_root, error);
        if (error) throw fs::filesystem_error("Cannot resolve repair output root", _root, error);
        _sourceRoot = fs::weakly_canonical(sourceRoot, error);
        if (error) throw fs::filesystem_error("Cannot resolve repair source root", sourceRoot, error);
        if (isSameOrChildPath(_canonicalRoot, _sourceRoot)) {
            throw std::runtime_error("Repair output root overlaps its source library.");
        }

        auto rootHandle = std::make_shared<SafeOutputDirectoryHandle>();
#ifdef _WIN32
        if (PlatformUtils::IsLinkOrReparsePoint(_root)) {
            throw std::runtime_error("Repair output root is a reparse point.");
        }
        rootHandle->handle = ::CreateFileW(PlatformUtils::WindowsLongPath(_root).c_str(),
            FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
            OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (rootHandle->handle == INVALID_HANDLE_VALUE) {
            throw fs::filesystem_error("Cannot open repair output root", _root,
                std::error_code(static_cast<int>(GetLastError()), std::system_category()));
        }
        BY_HANDLE_FILE_INFORMATION information{};
        if (!GetFileInformationByHandle(rootHandle->handle, &information) ||
            (information.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
            (information.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            throw std::runtime_error("Repair output root is not a real directory.");
        }
#else
        rootHandle->descriptor = ::open(_root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
        if (rootHandle->descriptor < 0) {
            throw fs::filesystem_error("Cannot open repair output root", _root,
                std::error_code(errno, std::generic_category()));
        }
#endif
        _directories.emplace(fs::path{}, std::move(rootHandle));
        Validate();
    }

    bool Validate() const
    {
        for (const auto& [relative, directory] : _directories) {
            const auto actual = ResolveDirectory(directory);
            std::error_code error;
            const auto canonical = fs::weakly_canonical(actual, error);
            const auto expected = (relative.empty() ? _canonicalRoot : _canonicalRoot / relative).lexically_normal();
            if (error || !samePath(normalizedPath(canonical), normalizedPath(expected)) ||
                isSameOrChildPath(canonical, _sourceRoot)) {
                throw std::runtime_error("Repair output directory changed or overlaps its source: " +
                    utf8(_root / relative));
            }
        }
        return true;
    }

    void EnsureDirectory(const fs::path& relative)
    {
        (void)Directory(relative, true);
    }

    void CreateDirectoryExclusive(const fs::path& relative)
    {
        if (relative.empty() || relative.has_parent_path() || relative.is_absolute() ||
            relative == "." || relative == "..") {
            throw std::runtime_error("Repair marker must be a single directory name.");
        }
#ifdef _WIN32
        if (!CreateDirectoryW(PlatformUtils::WindowsLongPath(_root / relative).c_str(), nullptr)) {
            throw fs::filesystem_error("Cannot reserve repair marker", _root / relative,
                std::error_code(static_cast<int>(GetLastError()), std::system_category()));
        }
#else
        const auto name = relative.native();
        const auto root = _directories.at(fs::path{});
        if (::mkdirat(root->descriptor, name.c_str(), 0777) != 0) {
            throw fs::filesystem_error("Cannot reserve repair marker", _root / relative,
                std::error_code(errno, std::generic_category()));
        }
#endif
        (void)Directory(relative, false);
        Validate();
    }

    std::unique_ptr<SafeOutputFile> CreateOutputFile(const fs::path& relative)
    {
        if (relative.empty() || relative.filename() == "." || relative.filename() == ".." ||
            relative.filename().has_parent_path() || relative.is_absolute()) {
            throw std::runtime_error("Invalid repair output filename: " + utf8(relative));
        }
        auto parent = Directory(relative.parent_path(), true);
        Validate();
        return std::make_unique<SafeOutputFile>(*this, std::move(parent), relative.filename());
    }

    void RemoveDirectory(const fs::path& relative)
    {
        auto directory = Directory(relative.parent_path(), false);
        auto marker = Directory(relative, false);
#ifdef _WIN32
        BY_HANDLE_FILE_INFORMATION expected{};
        if (!GetFileInformationByHandle(marker->handle, &expected)) {
            throw fs::filesystem_error("Cannot inspect repair marker", _root / relative,
                std::error_code(static_cast<int>(GetLastError()), std::system_category()));
        }
        // A DELETE-access directory handle blocks renames of its children on Windows. Reopen
        // only for removal, retaining the original identity across the reopen.
        SafeOutputDirectoryHandle original;
        original.handle = CreateFileW(PlatformUtils::WindowsLongPath(_root / relative).c_str(),
            FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
            OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (original.handle == INVALID_HANDLE_VALUE) {
            throw fs::filesystem_error("Cannot retain repair marker identity", _root / relative,
                std::error_code(static_cast<int>(GetLastError()), std::system_category()));
        }
        if (!CloseHandle(marker->handle)) {
            throw fs::filesystem_error("Cannot release repair marker", _root / relative,
                std::error_code(static_cast<int>(GetLastError()), std::system_category()));
        }
        marker->handle = INVALID_HANDLE_VALUE;
        marker->handle = CreateFileW(PlatformUtils::WindowsLongPath(_root / relative).c_str(),
            DELETE | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
            OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (marker->handle == INVALID_HANDLE_VALUE) {
            throw fs::filesystem_error("Cannot open repair marker for removal", _root / relative,
                std::error_code(static_cast<int>(GetLastError()), std::system_category()));
        }
        BY_HANDLE_FILE_INFORMATION actual{};
        if (!GetFileInformationByHandle(marker->handle, &actual)) {
            throw fs::filesystem_error("Cannot inspect repair marker for removal", _root / relative,
                std::error_code(static_cast<int>(GetLastError()), std::system_category()));
        }
        if ((actual.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
            (actual.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
            actual.dwVolumeSerialNumber != expected.dwVolumeSerialNumber ||
            actual.nFileIndexHigh != expected.nFileIndexHigh || actual.nFileIndexLow != expected.nFileIndexLow) {
            throw std::runtime_error("Repair marker changed before removal: " + utf8(_root / relative));
        }
        FILE_DISPOSITION_INFO disposition{ TRUE };
        if (!SetFileInformationByHandle(marker->handle, FileDispositionInfo,
                &disposition, sizeof(disposition))) {
            throw fs::filesystem_error("Cannot remove repair marker", _root / relative,
                std::error_code(static_cast<int>(GetLastError()), std::system_category()));
        }
#else
        struct stat opened{}, named{};
        if (::fstat(marker->descriptor, &opened) != 0 ||
            ::fstatat(directory->descriptor, relative.filename().c_str(), &named, AT_SYMLINK_NOFOLLOW) != 0 ||
            opened.st_dev != named.st_dev || opened.st_ino != named.st_ino ||
            ::unlinkat(directory->descriptor, relative.filename().c_str(), AT_REMOVEDIR) != 0) {
            throw fs::filesystem_error("Cannot remove repair marker", _root / relative,
                std::error_code(errno, std::generic_category()));
        }
#endif
        _directories.erase(relative);
        Validate();
    }

private:
    friend class SafeOutputFile;

    fs::path ResolveDirectory(const std::shared_ptr<SafeOutputDirectoryHandle>& directory) const
    {
#ifdef _WIN32
        std::wstring value(512, L'\0');
        for (;;) {
            const DWORD length = GetFinalPathNameByHandleW(directory->handle, value.data(),
                static_cast<DWORD>(value.size()), FILE_NAME_NORMALIZED);
            if (length == 0) {
                throw fs::filesystem_error("Cannot resolve repair output directory",
                    _root / directory->relative,
                    std::error_code(static_cast<int>(GetLastError()), std::system_category()));
            }
            if (length < value.size()) {
                value.resize(length);
                return fs::path(value);
            }
            value.resize(static_cast<std::size_t>(length) + 1);
        }
#elif defined(__APPLE__)
        std::array<char, PATH_MAX> value{};
        if (::fcntl(directory->descriptor, F_GETPATH, value.data()) != 0) {
            throw fs::filesystem_error("Cannot resolve repair output directory",
                _root / directory->relative, std::error_code(errno, std::generic_category()));
        }
        return fs::path(value.data());
#else
        const auto descriptorPath = fs::path("/proc/self/fd") / std::to_string(directory->descriptor);
        std::array<char, PATH_MAX> value{};
        const auto length = ::readlink(descriptorPath.c_str(), value.data(), value.size() - 1);
        if (length < 0) {
            throw fs::filesystem_error("Cannot resolve repair output directory",
                _root / directory->relative, std::error_code(errno, std::generic_category()));
        }
        value[static_cast<std::size_t>(length)] = '\0';
        return fs::path(value.data());
#endif
    }

    std::shared_ptr<SafeOutputDirectoryHandle> Directory(fs::path relative, bool create)
    {
        if (relative.is_absolute()) throw std::runtime_error("Repair output path must be relative.");
        relative = relative.lexically_normal();
        if (relative == ".") relative.clear();
        fs::path prefix;
        auto parent = _directories.at(fs::path{});
        for (const auto& component : relative) {
            if (component.empty() || component == ".") continue;
            if (component == ".." || component.has_root_path()) {
                throw std::runtime_error("Repair output path escaped its root: " + utf8(relative));
            }
            prefix /= component;
            const auto found = _directories.find(prefix);
            if (found != _directories.end()) {
                parent = found->second;
                continue;
            }
            auto child = std::make_shared<SafeOutputDirectoryHandle>();
            child->relative = prefix;
#ifdef _WIN32
            const auto childPath = _root / prefix;
            DWORD attributes = GetFileAttributesW(PlatformUtils::WindowsLongPath(childPath).c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES) {
                const DWORD inspectError = GetLastError();
                if (!create || (inspectError != ERROR_FILE_NOT_FOUND && inspectError != ERROR_PATH_NOT_FOUND)) {
                    throw fs::filesystem_error("Cannot inspect repair output directory", childPath,
                        std::error_code(static_cast<int>(inspectError), std::system_category()));
                }
                if (!CreateDirectoryW(PlatformUtils::WindowsLongPath(childPath).c_str(), nullptr) &&
                    GetLastError() != ERROR_ALREADY_EXISTS) {
                    throw fs::filesystem_error("Cannot create repair output directory", childPath,
                        std::error_code(static_cast<int>(GetLastError()), std::system_category()));
                }
            }
            child->handle = ::CreateFileW(PlatformUtils::WindowsLongPath(childPath).c_str(),
                FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
            if (child->handle == INVALID_HANDLE_VALUE) {
                throw fs::filesystem_error("Cannot open repair output directory", childPath,
                    std::error_code(static_cast<int>(GetLastError()), std::system_category()));
            }
            BY_HANDLE_FILE_INFORMATION information{};
            if (!GetFileInformationByHandle(child->handle, &information) ||
                (information.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
                (information.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                throw std::runtime_error(
                    "Repair output contains a redirected or unverifiable directory component: " + utf8(childPath));
            }
#else
            const auto componentName = component.native();
            if (create && ::mkdirat(parent->descriptor, componentName.c_str(), 0777) != 0 &&
                errno != EEXIST) {
                throw fs::filesystem_error("Cannot create repair output directory", _root / prefix,
                    std::error_code(errno, std::generic_category()));
            }
            child->descriptor = ::openat(parent->descriptor, componentName.c_str(),
                O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
            if (child->descriptor < 0) {
                throw fs::filesystem_error("Cannot open repair output directory", _root / prefix,
                    std::error_code(errno, std::generic_category()));
            }
#endif
            _directories.emplace(prefix, child);
            Validate();
            parent = std::move(child);
        }
        Validate();
        return parent;
    }

    fs::path _root;
    fs::path _canonicalRoot;
    fs::path _sourceRoot;
    std::map<fs::path, std::shared_ptr<SafeOutputDirectoryHandle>> _directories;
};

SafeOutputFile::SafeOutputFile(SafeOutputTree& tree,
    std::shared_ptr<SafeOutputDirectoryHandle> parent, fs::path name)
    : _tree(tree), _parent(std::move(parent)), _name(std::move(name))
{
#ifdef _WIN32
    const auto path = _tree._root / _parent->relative / _name;
    _handle = ::CreateFileW(PlatformUtils::WindowsLongPath(path).c_str(),
        GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (_handle == INVALID_HANDLE_VALUE) {
        throw fs::filesystem_error("Cannot create repair temporary", path,
            std::error_code(static_cast<int>(GetLastError()), std::system_category()));
    }
    if (!GetFileInformationByHandle(_handle, &_identity) ||
        (_identity.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0) {
        CloseHandle(_handle);
        _handle = INVALID_HANDLE_VALUE;
        throw std::runtime_error("Repair temporary is not a regular file: " + utf8(path));
    }
#else
    const auto nameValue = _name.native();
    _descriptor = ::openat(_parent->descriptor, nameValue.c_str(),
        O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0666);
    if (_descriptor < 0) {
        throw fs::filesystem_error("Cannot create repair temporary", _tree._root / _parent->relative / _name,
            std::error_code(errno, std::generic_category()));
    }
    struct stat information{};
    if (::fstat(_descriptor, &information) != 0 || !S_ISREG(information.st_mode)) {
        ::close(_descriptor);
        _descriptor = -1;
        throw std::runtime_error("Repair temporary is not a regular file.");
    }
    _device = information.st_dev;
    _inode = information.st_ino;
#endif
}

SafeOutputFile::~SafeOutputFile()
{
    RemoveTemporary();
#ifdef _WIN32
    if (_verifyHandle != INVALID_HANDLE_VALUE) CloseHandle(_verifyHandle);
    if (_handle != INVALID_HANDLE_VALUE) CloseHandle(_handle);
#else
    if (_descriptor >= 0) ::close(_descriptor);
#endif
}

void SafeOutputFile::Write(const char* data, std::size_t size)
{
    if (!_tree.Validate()) throw std::runtime_error("Repair output path changed during staging.");
    while (size != 0) {
#ifdef _WIN32
        const DWORD chunk = static_cast<DWORD>((std::min)(size,
            static_cast<std::size_t>((std::numeric_limits<DWORD>::max)())));
        DWORD written = 0;
        if (!WriteFile(_handle, data, chunk, &written, nullptr) || written == 0) {
            throw fs::filesystem_error("Cannot write repair temporary",
                _tree._root / _parent->relative / _name,
                std::error_code(static_cast<int>(GetLastError()), std::system_category()));
        }
        const auto count = static_cast<std::size_t>(written);
#else
        const auto count = ::write(_descriptor, data, size);
        if (count < 0) {
            if (errno == EINTR) continue;
            throw fs::filesystem_error("Cannot write repair temporary",
                _tree._root / _parent->relative / _name,
                std::error_code(errno, std::generic_category()));
        }
        if (count == 0) throw std::runtime_error("Cannot write repair temporary.");
#endif
        data += count;
        size -= count;
    }
}

void SafeOutputFile::CopyFrom(const fs::path& source)
{
    std::ifstream input(source, std::ios::binary);
    if (!input) throw fs::filesystem_error("Cannot open repair source for copying", source,
        std::make_error_code(std::errc::io_error));
    std::array<char, 64 * 1024> buffer{};
    while (input) {
        input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const auto count = input.gcount();
        if (count > 0) Write(buffer.data(), static_cast<std::size_t>(count));
    }
    if (!input.eof()) throw fs::filesystem_error("Cannot read repair source for copying", source,
        std::make_error_code(std::errc::io_error));
}

void SafeOutputFile::Flush()
{
#ifdef _WIN32
    if (!FlushFileBuffers(_handle)) {
        throw fs::filesystem_error("Cannot flush repair temporary",
            _tree._root / _parent->relative / _name,
            std::error_code(static_cast<int>(GetLastError()), std::system_category()));
    }
    if (!GetFileInformationByHandle(_handle, &_identity)) {
        throw fs::filesystem_error("Cannot inspect flushed repair temporary",
            _tree._root / _parent->relative / _name,
            std::error_code(static_cast<int>(GetLastError()), std::system_category()));
    }
    const auto path = _tree._root / _parent->relative / _name;
    // Windows can finalize the last-write timestamp only when the writer closes.
    if (!CloseHandle(_handle)) {
        throw fs::filesystem_error("Cannot close flushed repair temporary", path,
            std::error_code(static_cast<int>(GetLastError()), std::system_category()));
    }
    _handle = INVALID_HANDLE_VALUE;
    _verifyHandle = ::CreateFileW(PlatformUtils::WindowsLongPath(path).c_str(),
        GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (_verifyHandle == INVALID_HANDLE_VALUE) {
        throw fs::filesystem_error("Cannot lock flushed repair temporary for verification", path,
            std::error_code(static_cast<int>(GetLastError()), std::system_category()));
    }
    _identity = verifyOutputIdentity(_verifyHandle, _identity, path, false);
    _tree.Validate();
#else
    if (::fsync(_descriptor) != 0) {
        throw fs::filesystem_error("Cannot flush repair temporary",
            _tree._root / _parent->relative / _name,
            std::error_code(errno, std::generic_category()));
    }
#endif
}

fs::path SafeOutputFile::VerificationPath() const
{
#ifdef _WIN32
    const HANDLE handle = _verifyHandle != INVALID_HANDLE_VALUE ? _verifyHandle : _handle;
    std::wstring value(512, L'\0');
    for (;;) {
        const DWORD length = GetFinalPathNameByHandleW(handle, value.data(),
            static_cast<DWORD>(value.size()), FILE_NAME_NORMALIZED);
        if (length == 0) {
            throw fs::filesystem_error("Cannot resolve repair temporary",
                _tree._root / _parent->relative / _name,
                std::error_code(static_cast<int>(GetLastError()), std::system_category()));
        }
        if (length < value.size()) {
            value.resize(length);
            return fs::path(value);
        }
        value.resize(static_cast<std::size_t>(length) + 1);
    }
#elif defined(__APPLE__)
    std::array<char, PATH_MAX> value{};
    if (::fcntl(_descriptor, F_GETPATH, value.data()) != 0) {
        throw fs::filesystem_error("Cannot resolve repair temporary",
            _tree._root / _parent->relative / _name,
            std::error_code(errno, std::generic_category()));
    }
    return fs::path(value.data());
#else
    return fs::path("/proc/self/fd") / std::to_string(_descriptor);
#endif
}

bool SafeOutputFile::Install(const fs::path& targetName, bool overwrite)
{
    if (targetName.empty() || targetName.filename() != targetName || targetName == "." || targetName == "..") {
        throw std::runtime_error("Repair install target must be a filename.");
    }
    _tree.Validate();
#ifdef _WIN32
    if (_handle != INVALID_HANDLE_VALUE || _verifyHandle == INVALID_HANDLE_VALUE) {
        throw std::runtime_error("Repair temporary must be flushed and locked before installation.");
    }
    const auto tempPath = _tree._root / _parent->relative / _name;
    const auto stagedIdentity = verifyOutputIdentity(_verifyHandle, _identity, tempPath, true);
    if (!CloseHandle(_verifyHandle)) {
        throw fs::filesystem_error("Cannot close verified repair temporary", tempPath,
            std::error_code(static_cast<int>(GetLastError()), std::system_category()));
    }
    _verifyHandle = INVALID_HANDLE_VALUE;
    HANDLE renameHandle = CreateFileW(PlatformUtils::WindowsLongPath(tempPath).c_str(),
        DELETE | GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (renameHandle == INVALID_HANDLE_VALUE) {
        throw fs::filesystem_error("Cannot lock verified repair temporary", tempPath,
            std::error_code(static_cast<int>(GetLastError()), std::system_category()));
    }
    try {
        (void)verifyOutputIdentity(renameHandle, stagedIdentity, tempPath, true);
    }
    catch (const std::exception&) {
        CloseHandle(renameHandle);
        throw;
    }
    CloseHandle(renameHandle);
    const auto installedPath = _tree._root / _parent->relative / targetName;
    const DWORD moveFlags = MOVEFILE_WRITE_THROUGH | (overwrite ? MOVEFILE_REPLACE_EXISTING : 0);
    if (!MoveFileExW(PlatformUtils::WindowsLongPath(tempPath).c_str(),
            PlatformUtils::WindowsLongPath(installedPath).c_str(), moveFlags)) {
        const auto error = std::error_code(static_cast<int>(GetLastError()), std::system_category());
        if (!overwrite && (error == std::errc::file_exists ||
                error.value() == ERROR_ALREADY_EXISTS || error.value() == ERROR_FILE_EXISTS)) return false;
        throw fs::filesystem_error("Cannot install verified repair output", installedPath, error);
    }
    _name = targetName;
    _verifyHandle = ::CreateFileW(PlatformUtils::WindowsLongPath(installedPath).c_str(),
        GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (_verifyHandle == INVALID_HANDLE_VALUE) {
        throw fs::filesystem_error("Cannot open installed repair output for verification", installedPath,
            std::error_code(static_cast<int>(GetLastError()), std::system_category()));
    }
    (void)verifyOutputIdentity(_verifyHandle, stagedIdentity, installedPath, true);
    _installed = true;
#else
    struct stat staged{};
    if (_descriptor < 0 || ::fstat(_descriptor, &staged) != 0) {
        throw fs::filesystem_error("Cannot inspect verified repair temporary",
            _tree._root / _parent->relative / _name,
            std::error_code(errno, std::generic_category()));
    }
    struct stat named{};
    if (::fstatat(_parent->descriptor, _name.c_str(), &named, AT_SYMLINK_NOFOLLOW) != 0 ||
        !S_ISREG(named.st_mode) || named.st_dev != staged.st_dev || named.st_ino != staged.st_ino) {
        throw std::runtime_error("Repair temporary changed after verification.");
    }
    struct stat target{};
    const auto targetValue = targetName.native();
    const bool targetExists = ::fstatat(_parent->descriptor, targetValue.c_str(),
        &target, AT_SYMLINK_NOFOLLOW) == 0;
    if (!targetExists && errno != ENOENT) {
        throw fs::filesystem_error("Cannot inspect repair destination",
            _tree._root / _parent->relative / targetName,
            std::error_code(errno, std::generic_category()));
    }
    if (targetExists && S_ISLNK(target.st_mode)) {
        throw std::runtime_error("Repair destination became a link before installation.");
    }
    if (targetExists && !overwrite) return false;
    int result = 0;
    if (overwrite) {
        result = ::renameat(_parent->descriptor, _name.c_str(),
            _parent->descriptor, targetValue.c_str());
    }
    else {
        result = ::linkat(_parent->descriptor, _name.c_str(),
            _parent->descriptor, targetValue.c_str(), 0);
        if (result == 0) {
            if (::unlinkat(_parent->descriptor, _name.c_str(), 0) != 0) {
                throw fs::filesystem_error("Cannot remove installed repair temporary",
                    _tree._root / _parent->relative / _name,
                    std::error_code(errno, std::generic_category()));
            }
        }
    }
    if (result != 0) {
        if (!overwrite && errno == EEXIST) return false;
        throw fs::filesystem_error("Cannot install verified repair output",
            _tree._root / _parent->relative / targetName,
            std::error_code(errno, std::generic_category()));
    }
    _name = targetName;
    _installed = true;
    if (::fstatat(_parent->descriptor, targetValue.c_str(), &named, AT_SYMLINK_NOFOLLOW) != 0 ||
        !S_ISREG(named.st_mode) || named.st_dev != staged.st_dev || named.st_ino != staged.st_ino) {
        throw std::runtime_error("Installed repair output changed during publication.");
    }
#endif
    _tree.Validate();
    return true;
}

void SafeOutputFile::RemoveTemporary() noexcept
{
    if (_installed) return;
#ifdef _WIN32
    if (_verifyHandle != INVALID_HANDLE_VALUE) {
        CloseHandle(_verifyHandle);
        _verifyHandle = INVALID_HANDLE_VALUE;
    }
    if (_handle != INVALID_HANDLE_VALUE) {
        CloseHandle(_handle);
        _handle = INVALID_HANDLE_VALUE;
    }
    const auto path = _tree._root / _parent->relative / _name;
    HANDLE handle = CreateFileW(PlatformUtils::WindowsLongPath(path).c_str(),
        DELETE | FILE_READ_ATTRIBUTES, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) {
            spdlog::error("Cannot open repair temporary for cleanup '{}': {}",
                utf8(path), std::error_code(static_cast<int>(error), std::system_category()).message());
        }
        return;
    }
    BY_HANDLE_FILE_INFORMATION current{};
    const bool sameFile = GetFileInformationByHandle(handle, &current) &&
        current.dwVolumeSerialNumber == _identity.dwVolumeSerialNumber &&
        current.nFileIndexHigh == _identity.nFileIndexHigh &&
        current.nFileIndexLow == _identity.nFileIndexLow &&
        (current.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
    if (sameFile) {
        FILE_DISPOSITION_INFO disposition{ TRUE };
        if (!SetFileInformationByHandle(handle, FileDispositionInfo, &disposition, sizeof(disposition))) {
            spdlog::error("Cannot remove repair temporary '{}': {}", utf8(path),
                std::error_code(static_cast<int>(GetLastError()), std::system_category()).message());
        }
    }
    else {
        spdlog::error("Repair temporary changed before cleanup; leaving it untouched: '{}'.", utf8(path));
    }
    CloseHandle(handle);
#else
    if (_descriptor >= 0) {
        struct stat opened{}, named{};
        if (::fstat(_descriptor, &opened) != 0) {
            spdlog::error("Cannot inspect repair temporary for cleanup '{}': {}",
                utf8(_tree._root / _parent->relative / _name), std::error_code(errno, std::generic_category()).message());
            return;
        }
        if (::fstatat(_parent->descriptor, _name.c_str(), &named, AT_SYMLINK_NOFOLLOW) != 0) {
            if (errno != ENOENT) {
                spdlog::error("Cannot locate repair temporary for cleanup '{}': {}",
                    utf8(_tree._root / _parent->relative / _name), std::error_code(errno, std::generic_category()).message());
            }
            return;
        }
        if (opened.st_dev != named.st_dev || opened.st_ino != named.st_ino) {
            spdlog::error("Repair temporary changed before cleanup; leaving it untouched: '{}'.",
                utf8(_tree._root / _parent->relative / _name));
            return;
        }
        if (::unlinkat(_parent->descriptor, _name.c_str(), 0) != 0 && errno != ENOENT) {
            spdlog::error("Cannot remove repair temporary '{}': {}",
                utf8(_tree._root / _parent->relative / _name), std::error_code(errno, std::generic_category()).message());
        }
    }
#endif
}

using ReportWriter = rapidjson::Writer<rapidjson::StringBuffer>;
void writeDecoded(ReportWriter& writer, const RepairPcmProof& decoded)
{
    writer.Key("strictDecode"); writer.String(decoded.clean ? "passed" : "failed");
    if (decoded.samples != 0) {
        writer.Key("samplesPerChannel"); writer.Uint64(decoded.samples);
        writer.Key("partialPcm"); writer.Bool(!decoded.clean);
    }
    if (!decoded.format.empty()) {
        writer.Key("format"); writer.String(decoded.format.c_str());
    }
    if (!decoded.pcmSha256.empty()) {
        writer.Key("pcmSha256"); writer.String(decoded.pcmSha256.c_str());
    }
    if (!decoded.flacMd5.empty()) {writer.Key("flacPcmMd5"); writer.String(decoded.flacMd5.c_str());}
    if (!decoded.clean) {
        writer.Key("reason"); writer.String(decoded.error.c_str());
        if (decoded.errorOffset) {writer.Key("offset"); writer.Uint64(*decoded.errorOffset);}
        if (decoded.errorPacketSize) {writer.Key("packetLength"); writer.Uint64(*decoded.errorPacketSize);}
    }
}

std::string reportJson(const AudioRepair::Plan& plan, const std::string& status, const std::string& error)
{
    rapidjson::StringBuffer buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    writer.StartObject();
    const bool extended = !plan.categories.Legacy();
    writer.Key("schemaVersion"); writer.Int(extended ? 3 : 2);
    if (extended) {
        writer.Key("categories"); writer.StartObject();
        const auto mode = [&](const char* name, RepairIntegrity::Mode value) {
            writer.Key(name); writer.String(RepairIntegrity::ModeName(value).data());
        };
        mode("metadata", plan.categories.metadata);
        mode("integrity", plan.categories.integrity);
        mode("container", plan.categories.container);
        mode("decode", plan.categories.decode);
        writer.EndObject();
        if (plan.categories.recoverFlac) { writer.Key("recoverFlac"); writer.Bool(true); }
        writer.Key("decodeChecks"); writer.StartArray();
        for (const auto& [source, decoded] : plan.decoded) {
            writer.StartObject();
            writer.Key("source"); writer.String(utf8(source.lexically_relative(plan.input)).c_str());
            writeDecoded(writer, decoded);
            writer.EndObject();
        }
        writer.EndArray();
    }
    writer.Key("source"); writer.String(utf8(plan.input).c_str());
    writer.Key("output"); writer.String(utf8(plan.output).c_str());
    writer.Key("status"); writer.String(status.c_str());
    writer.Key("error"); writer.String(error.c_str());
    if (!plan.selectedPaths.empty()) {
        writer.Key("inspectionScope"); writer.String("selected-paths");
        writer.Key("pathSelection"); writer.StartObject();
        writer.Key("paths"); writer.StartArray();
        for (const auto& path : plan.selectedPaths) {
            const auto value = path.generic_u8string();
            writer.String(reinterpret_cast<const char*>(value.data()),
                static_cast<rapidjson::SizeType>(value.size()));
        }
        writer.EndArray();
        writer.Key("unselectedFilesInspected"); writer.Bool(false);
        writer.EndObject();
    }
    if (plan.catalogCandidateFilter) {
        const auto& selection = *plan.catalogCandidateFilter;
        writer.Key("inspectionScope"); writer.String("catalog-findings");
        writer.Key("catalogSelection"); writer.StartObject();
        writer.Key("libraryId"); writer.String(selection.libraryId.c_str());
        writer.Key("runId"); writer.String(selection.runId.c_str());
        writer.Key("generation"); writer.Uint64(selection.generation);
        writer.Key("findingCodes"); writer.StartArray();
        for (const auto& code : selection.findingCodes) writer.String(code.c_str());
        writer.EndArray();
        writer.Key("selectedFiles"); writer.Uint64(selection.paths.size());
        writer.Key("unselectedFilesInspected"); writer.Bool(false);
        writer.EndObject();
    }
    writer.Key("rules"); writer.StartArray();
    for (const auto& rule : RepairRules::Catalog()) {
        if (plan.rules.empty() ? RepairIntegrity::CategoryOf(rule.id) == "metadata" : plan.rules.contains(rule.id))
            writer.String(rule.id.c_str());
    }
    writer.EndArray();
    writer.Key("inspectedFiles"); writer.Uint64(plan.inspectedFiles);
    writer.Key("repairedFiles");
    writer.Uint64(static_cast<std::uint64_t>(std::count_if(plan.files.begin(), plan.files.end(),
        [](const AudioRepair::PlannedFile& file) { return file.repair && file.status == "installed"; })));
    writer.Key("copiedFiles");
    writer.Uint64(static_cast<std::uint64_t>(std::count_if(plan.files.begin(), plan.files.end(),
        [](const AudioRepair::PlannedFile& file) { return !file.repair && file.status == "installed"; })));
    writer.Key("conflicts"); writer.StartArray();
    for (const auto& conflict : plan.conflicts) writer.String(utf8(conflict).c_str());
    writer.EndArray();
    writer.Key("findings"); writer.StartArray();
    for (const auto& finding : plan.findings) {
        writer.StartObject();
        writer.Key("source"); writer.String(utf8(finding.source.lexically_relative(plan.input)).c_str());
        writer.Key("rule"); writer.String(finding.rule.c_str());
        writer.Key("status"); writer.String(finding.status.c_str());
        writer.Key("count"); writer.Uint64(finding.count);
        writer.Key("detail"); writer.String(finding.detail.c_str());
        if (extended) {
            const auto category = RepairIntegrity::CategoryOf(finding.rule);
            writer.Key("category"); writer.String(category.data());
            writer.Key("kind"); writer.String(finding.status == "informational" ? "observation" : "finding");
            writer.Key("detection"); writer.String(category == "decode" ? "strict-full-decode" :
                category == "io" ? "input-validation" : category == "integrity" ? "frame-inspection" : "byte-parsing");
            writer.Key("evidence"); writer.StartObject();
            if (finding.evidence) {
                const auto& e = *finding.evidence;
                if (category != "decode" || (plan.decoded.contains(finding.source) &&
                    plan.decoded.at(finding.source).errorOffset)) {writer.Key("offset"); writer.Uint64(e.offset);}
                if (category != "decode") {writer.Key("length"); writer.Uint64(e.length);}
                if (!e.expected.empty()) {writer.Key("expected"); writer.String(e.expected.c_str());}
                if (!e.observed.empty()) {writer.Key("observed"); writer.String(e.observed.c_str());}
            }
            writer.EndObject();
            writer.Key("proofStatus"); writer.String(!finding.proofStatus.empty() ? finding.proofStatus.c_str() :
                RepairIntegrity::CategoryOf(finding.rule) == "integrity" && finding.status == "repaired" ? "passed" :
                RepairIntegrity::CategoryOf(finding.rule) == "integrity" && finding.status == "repairable" ? "pending" :
                "not-required");
        }
        const auto impact = AudioRepair::DescribeFindingImpact(finding);
        writer.Key("risk"); writer.StartObject();
        writer.Key("label"); writer.String(impact.label.data(),
            static_cast<rapidjson::SizeType>(impact.label.size()));
        writer.Key("leavingUnchanged"); writer.String(impact.unchangedDetail.data(),
            static_cast<rapidjson::SizeType>(impact.unchangedDetail.size()));
        writer.Key("fixing"); writer.String(impact.fixDetail.data(),
            static_cast<rapidjson::SizeType>(impact.fixDetail.size()));
        writer.EndObject();
        writer.EndObject();
    }
    writer.EndArray();
    writer.Key("files"); writer.StartArray();
    for (const auto& file : plan.files) {
        writer.StartObject();
        writer.Key("source"); writer.String(utf8(file.source.lexically_relative(plan.input)).c_str());
        writer.Key("output"); writer.String(utf8(file.target.lexically_relative(plan.output)).c_str());
        writer.Key("action"); writer.String(file.repair ? "repair" : "copy");
        writer.Key("status"); writer.String(file.status.c_str());
        if (extended && file.repair) {
            writer.Key("editRegions"); writer.StartArray();
            for (const auto& [offset, length] : file.editRanges) {
                writer.StartObject(); writer.Key("offset"); writer.Uint64(offset);
                writer.Key("length"); writer.Uint64(length); writer.EndObject();
            }
            writer.EndArray();
            writer.Key("proof"); writer.StartObject();
            writer.Key("status"); writer.String(file.proof.status.c_str());
            if (!file.editDigest.empty()) {
                writer.Key("sourceFileSha256"); writer.String(file.sourceDigest.c_str());
                writer.Key("plannedEditSha256"); writer.String(file.editDigest.c_str());
                writer.Key("frameSamplesPerChannel"); writer.Uint64(file.frameSamples);
                if (file.declaredSamples) {writer.Key("originalDeclaredSamples"); writer.Uint64(file.declaredSamples);}
                if (!file.originalMd5.empty()) {writer.Key("originalFlacMd5"); writer.String(file.originalMd5.c_str());}
                if (file.proof.status == "passed") {writer.Key("unchangedBytes"); writer.String("verified");}
            }
            if (!file.proof.method.empty()) {writer.Key("method"); writer.String(file.proof.method.c_str());}
            if (!file.proof.error.empty()) {writer.Key("reason"); writer.String(file.proof.error.c_str());}
            const auto writePcm = [&](const char* key, const std::optional<RepairPcmProof>& decoded) {
                if (!decoded) return;
                writer.Key(key); writer.StartObject();
                writeDecoded(writer, *decoded);
                writer.EndObject();
            };
            writePcm("source", file.proof.source);
            writePcm("output", file.proof.output);
            writer.EndObject();
        }
        if (file.repair) {
            const bool installedRepair = file.status == "installed";
            writer.Key(installedRepair ? "appliedRules" : "plannedRules"); writer.StartArray();
            for (const auto& [rule, count] : file.fixes) {
                writer.StartObject();
                writer.Key("rule"); writer.String(rule.c_str());
                writer.Key("count"); writer.Uint64(count);
                writer.EndObject();
            }
            writer.EndArray();
            writer.Key("impact"); writer.StartObject();
            writer.Key("audio");
            writer.String(!file.editRanges.empty() ? (installedRepair ?
                "File bytes changed; decoded PCM was verified unchanged." :
                "An integrity edit requires strict verification before installation; no installed change is claimed.") : installedRepair
                ? (plan.decoded.contains(file.source) ? "Metadata edit preserved the original audio data range byte-for-byte; see decodeChecks." :
                    "Installed output was verified byte-identical across the audio data range; audio was not decoded.")
                : plan.dryRun
                    ? "The proposed edit preserves the audio data range byte-for-byte; it has not been installed or decoded."
                    : "No audio-preservation claim is made because this repair was not verified and installed.");
            writer.Key("metadata");
            writer.String(!file.editRanges.empty() ? (installedRepair ?
                "Only the declared edits were installed; all remaining bytes were compared with the source." :
                "Only the declared edit regions are proposed.") : installedRepair
                ? "Metadata named by the installed rules changed; FLAC padding may also change."
                : plan.dryRun
                    ? "The listed rules describe proposed metadata changes; FLAC padding may also change."
                    : "The listed rules were planned, but no metadata change is claimed as installed.");
            writer.EndObject();
        }
        else {
            writer.Key("impact");
            writer.String("File copied byte-for-byte; no audio or metadata changes.");
        }
        writer.EndObject();
    }
    writer.EndArray();
    writer.EndObject();
    return std::string(buffer.GetString(), buffer.GetSize());
}

std::string escapeHtml(std::string_view text)
{
    std::string escaped;
    for (const char ch : text) {
        switch (ch) {
        case '&': escaped += "&amp;"; break;
        case '<': escaped += "&lt;"; break;
        case '>': escaped += "&gt;"; break;
        default: escaped += ch; break;
        }
    }
    return escaped;
}

const char* severityName(AudioRepair::FindingImpact::Risk risk)
{
    using Risk = AudioRepair::FindingImpact::Risk;
    return risk == Risk::Review ? "High" : risk == Risk::Compatibility ? "Medium" : "Low";
}

std::string severityBadge(AudioRepair::FindingImpact::Risk risk)
{
    const std::string name = severityName(risk);
    std::string css = name;
    std::transform(css.begin(), css.end(), css.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return "<span class=\"sev " + css + "\">" + name + "</span>";
}

std::string_view issueTitle(std::string_view rule)
{
    static const std::map<std::string_view, std::string_view> titles{
        { "flac.leading-id3", "FLAC: ID3v2 tag before the FLAC data" },
        { "flac.trailing-tags", "FLAC: ID3v1/APE/Lyrics3 tags after the audio" },
        { "flac.multiple-comment-blocks", "FLAC: more than one tag (Vorbis comment) block" },
        { "flac.duplicate-comments", "FLAC: duplicate tag values" },
        { "flac.empty-comments", "FLAC: empty tags" },
        { "flac.invalid-comments", "FLAC: malformed tags" },
        { "flac.picture-descriptor", "FLAC: incorrect cover-art description" },
        { "flac.invalid-seektable", "FLAC: invalid seek table" },
        { "flac.missing-md5", "FLAC: missing audio checksum (MD5)" },
        { "flac.recover-streaminfo-format", "FLAC: incorrect channel count or bit depth in STREAMINFO" },
        { "flac.recover-streaminfo-order", "FLAC: misplaced STREAMINFO block" },
        { "flac.recover-comment-count", "FLAC: incorrect Vorbis comment count" },
        { "flac.recover-comment-length", "FLAC: incorrect Vorbis comment block length" },
        { "flac.stream-parameters", "FLAC: sample parameters change within the stream" },
        { "mp3.duplicate-id3v2", "MP3: more than one ID3v2 tag" },
        { "mp3.duplicate-frames", "MP3: duplicate tag fields" },
        { "mp3.empty-frames", "MP3: empty tag fields" },
        { "mp3.text-encoding", "MP3: text encoding not valid for ID3v2.3" },
        { "mp3.picture-mime", "MP3: incorrect cover-art type" },
        { "mp3.redundant-id3v1", "MP3: redundant ID3v1 tag" },
        { "mp3.ape-lyrics3", "MP3: APE or Lyrics3 tag" },
        { "mp3.stream-garbage", "MP3: unexpected bytes before the audio" },
        { "mp3.unsupported-id3-layout", "MP3: unsupported ID3v2 tag layout" },
        { "unreadable", "Unreadable file" },
    };
    const auto title = titles.find(rule);
    return title == titles.end() ? rule : title->second;
}

std::string summaryHtml(const AudioRepair::Plan& plan, std::string_view status, std::string_view error,
    bool preview = false)
{
    using AudioRepair::Finding;
    using Risk = AudioRepair::FindingImpact::Risk;
    enum class State { Planned, Repaired, Failed, NotAttempted, Review, Unreadable, Informational };

    const auto folderOf = [&](const fs::path& source) {
        return source.lexically_relative(plan.input).parent_path();
    };
    const auto folderName = [](const fs::path& folder) {
        return folder.empty() ? std::string("(Library root)") : utf8(folder);
    };
    std::map<fs::path, const AudioRepair::PlannedFile*> files;
    for (const auto& file : plan.files) files.emplace(file.source, &file);
    const auto fileFailed = [&](const fs::path& source) {
        const auto file = files.find(source);
        return file != files.end() && file->second->status == "failed";
    };
    const auto stateOf = [&](const Finding& finding) {
        if (finding.status == "informational") return State::Informational;
        if (finding.status == "unreadable") return State::Unreadable;
        if (finding.status == "manual-review") return State::Review;
        if (finding.status == "repaired") return State::Repaired;
        if (preview) return State::Planned;
        return fileFailed(finding.source) ? State::Failed : State::NotAttempted;
    };
    const auto stateLabel = [](State state) {
        switch (state) {
        case State::Planned: return "Planned fix";
        case State::Repaired: return "Fixed and verified";
        case State::Failed: return "Not fixed (repair failed)";
        case State::NotAttempted: return "Not fixed (not attempted)";
        case State::Review: return "Not changed (needs manual review)";
        case State::Informational: return "Observation (no repair)";
        default: return "Not changed (file could not be read)";
        }
    };
    const auto changeText = [&](const Finding& finding) {
        const auto state = stateOf(finding);
        std::string text = state == State::Planned || state == State::Failed || state == State::NotAttempted ?
            RepairRules::ProposedWording(finding.detail) : finding.detail;
        if (finding.count > 1) text += " (" + std::to_string(finding.count) + " items)";
        return std::string(stateLabel(state)) + ": " + escapeHtml(text);
    };
    const auto tracksIn = [&](const fs::path& folder, std::size_t affected) {
        const auto total = plan.folderTracks.find(folder);
        const auto count = total == plan.folderTracks.end() ? affected : (std::max)(total->second, affected);
        return affected >= count ? "all " + std::to_string(count) + " track(s)" :
            std::to_string(affected) + " of " + std::to_string(count) + " tracks";
    };

    // An issue is a rule plus whether it is review-only, so every finding in a group shares one severity and risk text.
    struct Issue {
        std::string key, anchor;
        AudioRepair::FindingImpact impact{};
        std::map<fs::path, std::vector<const Finding*>> albums;
        std::set<fs::path> tracks;
        std::size_t planned{}, repaired{}, failed{}, unattempted{}, review{}, informational{};
    };
    std::map<std::string, Issue> issues;
    std::map<fs::path, std::vector<const Finding*>> trackFindings;
    const auto keyOf = [](const Finding& finding) {
        const bool review = finding.status == "manual-review" || finding.status == "unreadable";
        return finding.rule + (review ? "#review" : "");
    };
    for (const auto& finding : plan.findings) {
        auto& issue = issues[keyOf(finding)];
        if (issue.key.empty()) {
            issue.key = keyOf(finding);
            issue.impact = AudioRepair::DescribeFindingImpact(finding);
            issue.anchor = "issue-" + issue.key;
            std::replace_if(issue.anchor.begin(), issue.anchor.end(),
                [](char ch) { return ch == '.' || ch == '#'; }, '-');
        }
        issue.albums[folderOf(finding.source)].push_back(&finding);
        issue.tracks.insert(finding.source);
        switch (stateOf(finding)) {
        case State::Planned: ++issue.planned; break;
        case State::Repaired: ++issue.repaired; break;
        case State::Failed: ++issue.failed; break;
        case State::NotAttempted: ++issue.unattempted; break;
        case State::Informational: ++issue.informational; break;
        default: ++issue.review; break;
        }
        trackFindings[finding.source].push_back(&finding);
    }
    std::vector<const Issue*> issueOrder;
    for (const auto& [key, issue] : issues) issueOrder.push_back(&issue);
    std::stable_sort(issueOrder.begin(), issueOrder.end(), [](const Issue* left, const Issue* right) {
        if (left->impact.risk != right->impact.risk) return left->impact.risk > right->impact.risk;
        if (left->failed != right->failed) return left->failed > right->failed;
        return left->tracks.size() > right->tracks.size();
    });
    std::map<std::string, std::size_t> issueRank;
    for (std::size_t index = 0; index < issueOrder.size(); ++index) issueRank[issueOrder[index]->key] = index;
    const auto issueKeysOf = [&](const std::vector<const Finding*>& findings) {
        std::vector<std::string> keys;
        for (const auto* finding : findings) {
            auto key = keyOf(*finding);
            if (std::find(keys.begin(), keys.end(), key) == keys.end()) keys.push_back(std::move(key));
        }
        std::sort(keys.begin(), keys.end(), [&](const auto& left, const auto& right) {
            return issueRank[left] < issueRank[right];
        });
        return keys;
    };
    const auto issueLink = [&](const std::string& key) {
        const auto& issue = issues.at(key);
        return severityBadge(issue.impact.risk) + " <a href=\"#" + issue.anchor + "\">" +
            escapeHtml(issueTitle(issue.key.substr(0, issue.key.find('#')))) +
            (issue.key.ends_with("#review") ? " (review only)" : "") + "</a>";
    };
    const auto trackRisk = [&](const std::vector<const Finding*>& findings) {
        auto risk = Risk::Low;
        for (const auto* finding : findings) risk = (std::max)(risk, AudioRepair::DescribeFindingImpact(*finding).risk);
        return risk;
    };

    struct Album {
        fs::path folder;
        std::string anchor;
        Risk risk = Risk::Low;
        std::vector<fs::path> tracks;
        std::vector<std::string> issueKeys;
        std::vector<fs::path> failedCopies;
        std::size_t multiIssueTracks{}, repaired{}, copied{}, pending{}, failed{};
    };
    std::map<fs::path, Album> albums;
    for (const auto& [track, findings] : trackFindings) {
        auto& album = albums[folderOf(track)];
        album.tracks.push_back(track);
        album.risk = (std::max)(album.risk, trackRisk(findings));
        if (issueKeysOf(findings).size() > 1) ++album.multiIssueTracks;
        for (const auto& key : issueKeysOf(findings)) {
            if (std::find(album.issueKeys.begin(), album.issueKeys.end(), key) == album.issueKeys.end()) {
                album.issueKeys.push_back(key);
            }
        }
    }
    for (const auto& file : plan.files) {
        if (file.status == "failed" && !file.repair) albums[folderOf(file.source)].failedCopies.push_back(file.source);
    }
    std::size_t totalRepaired = 0, totalCopied = 0, totalPending = 0, totalFailed = 0, multiIssueTracks = 0;
    for (const auto& file : plan.files) {
        const auto album = albums.find(folderOf(file.source));
        const auto count = [&](std::size_t& total, std::size_t Album::*field) {
            ++total;
            if (album != albums.end()) ++(album->second.*field);
        };
        if (file.status == "installed") count(file.repair ? totalRepaired : totalCopied, file.repair ? &Album::repaired : &Album::copied);
        else if (file.status == "failed") count(totalFailed, &Album::failed);
        else if (preview && !file.repair) count(totalCopied, &Album::copied);
        else if (file.repair) count(totalPending, &Album::pending);
    }
    std::vector<Album*> albumOrder;
    for (auto& [folder, album] : albums) {
        album.folder = folder;
        std::sort(album.issueKeys.begin(), album.issueKeys.end(), [&](const auto& left, const auto& right) {
            return issueRank[left] < issueRank[right];
        });
        std::stable_sort(album.tracks.begin(), album.tracks.end(), [&](const auto& left, const auto& right) {
            return trackRisk(trackFindings[left]) > trackRisk(trackFindings[right]);
        });
        multiIssueTracks += album.multiIssueTracks;
        albumOrder.push_back(&album);
    }
    // Severity is the primary key; repair status only breaks ties within a severity.
    const auto statusPriority = [preview](const Album& album) {
        if (!preview && album.failed) return 2;
        if (!preview && album.pending) return 1;
        return 0;
    };
    std::stable_sort(albumOrder.begin(), albumOrder.end(), [&](const Album* left, const Album* right) {
        if (left->risk != right->risk) return left->risk > right->risk;
        if (statusPriority(*left) != statusPriority(*right)) return statusPriority(*left) > statusPriority(*right);
        return left->tracks.size() > right->tracks.size();
    });
    for (std::size_t index = 0; index < albumOrder.size(); ++index) {
        albumOrder[index]->anchor = "album-" + std::to_string(index + 1);
    }
    std::map<fs::path, std::string> albumAnchors;
    for (const auto* album : albumOrder) albumAnchors[album->folder] = album->anchor;

    const char* title = plan.categories.Legacy() ?
        (preview ? "Metadata repair plan (preview, no files changed)" : "Metadata repair results") :
        (preview ? "Audio repair plan (preview, no files changed)" : "Audio repair results");
    std::ostringstream html;
    html << R"HTML(<!doctype html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1">
<title>)HTML" << title << R"HTML(</title>
<style>
body {font: 1rem/1.5 system-ui, sans-serif; max-width: 72rem; margin: 2rem auto; padding: 0 1rem; overflow-wrap: anywhere}
details {border: 1px solid #888; border-radius: .4rem; margin: .65rem 0; padding: .65rem}
details details {margin-left: .5rem}
summary {cursor: pointer} input {font: inherit; width: min(28rem, 95%)} li {margin: .4rem 0}
.sev {display: inline-block; min-width: 4.2rem; text-align: center; border-radius: .3rem; padding: 0 .3rem; font-size: .85rem; font-weight: 600; border: 1px solid}
.sev.high {background: #fde2e1; color: #8a1c13} .sev.medium {background: #fff3cd; color: #6b4e00} .sev.low {background: #e3f1e6; color: #1f5130}
.risk {margin: .3rem 0 .6rem; padding: .4rem .6rem; border-left: .25rem solid #888}
.note {color: #555; font-size: .9rem}
</style>
</head><body><main><h1>)HTML" << title << R"HTML(</h1>
)HTML";
    html << "<p>Source: " << escapeHtml(utf8(plan.input)) << "<br>Run status: " << escapeHtml(status) << "</p>";
    html << "<p>Categories: " << RepairIntegrity::Describe(plan.categories)
         << ". Audio integrity fixes change file bytes but never decoded audio.</p>";
    if (!plan.selectedPaths.empty()) {
        html << "<p><strong>Partial inspection:</strong> " << plan.selectedPaths.size()
             << " selected file/album paths; " << plan.inspectedFiles
             << " audio files freshly inspected. Unselected audio was not inspected. "
                "Unchanged companions in repaired folders may be copied.</p>";
    }
    if (plan.catalogCandidateFilter) {
        const auto& selection = *plan.catalogCandidateFilter;
        html << "<p><strong>Partial inspection:</strong> " << selection.paths.size()
             << " files selected by catalog findings ";
        for (std::size_t index = 0; index < selection.findingCodes.size(); ++index) {
            if (index != 0) html << ", ";
            html << "<code>" << escapeHtml(selection.findingCodes[index]) << "</code>";
        }
        html << " from library <code>" << escapeHtml(selection.libraryId)
             << "</code>, run <code>" << escapeHtml(selection.runId)
             << "</code>, generation " << selection.generation << "; "
             << plan.inspectedFiles << " selected file(s) freshly inspected"
             << ". Unselected files were not inspected; these findings only select candidates and do not "
                "replace fresh repair inspection.</p>";
    }
    if (!error.empty()) html << "<p><strong>Error:</strong> " << escapeHtml(error) << "</p>";
    html << "<ul>";
    if (preview) {
        html << "<li>No repairs have run. Changes below are proposed, not made.</li><li>" << plan.inspectedFiles
             << " audio files inspected; " << trackFindings.size() << " track(s) with findings in " << albums.size()
             << " album folder(s).</li><li>" << totalPending << " file(s) planned for repair; " << totalCopied
             << " other file(s) in the same folders planned to be copied unchanged.</li>";
    }
    else {
        html << "<li>" << trackFindings.size() << " track(s) with findings in " << albums.size()
             << " album folder(s).</li><li>" << totalRepaired << " repaired, " << totalCopied << " copied unchanged, "
             << totalFailed << " failed, " << totalPending << " repairs not attempted.</li>";
    }
    html << "<li>" << issues.size() << " distinct issue(s); " << multiIssueTracks
         << " track(s) have more than one issue.</li></ul>";
    if (!preview) {
        html << R"HTML(<p class="note">Only verified outputs are installed. Metadata-only edits preserve the original audio byte range; integrity edits require strict decoded-PCM proof.
Unresolved findings were not fixed; another repair may have changed the same file.
See <a href="repair-report.json">the JSON report</a> for the full file inventory.</p>
)HTML";
    }
    html << "<p class=\"note\">Severity: " << severityBadge(Risk::Review)
         << " needs manual review, no automatic fix; " << severityBadge(Risk::Compatibility)
         << " safe for the audio, but some players may show tags differently; " << severityBadge(Risk::Low)
         << " minor metadata clean-up.</p>";
    html << R"HTML(
<label for="filter">Filter issues, albums, tracks, or changes</label><br>
<input type="search" id="filter" hidden>
<p id="matches" role="status"></p>
)HTML";

    html << "<h2>Issues by severity</h2>";
    if (issueOrder.empty()) html << "<p>No findings.</p>";
    for (const auto* issue : issueOrder) {
        const auto rule = issue->key.substr(0, issue->key.find('#'));
        html << "<details data-search-group=\"issue\" id=\"" << issue->anchor << "\"><summary>"
             << severityBadge(issue->impact.risk) << " <strong>" << escapeHtml(issueTitle(rule))
             << (issue->key.ends_with("#review") ? " (review only)" : "") << "</strong> <small>"
             << escapeHtml(rule) << "</small> - " << issue->tracks.size() << " track(s) in "
             << issue->albums.size() << " album(s)";
        const std::pair<std::size_t, const char*> counts[]{ { issue->planned, "planned" },
            { issue->repaired, "fixed" }, { issue->failed, "failed" }, { issue->unattempted, "not attempted" },
            { issue->review, "review only" }, { issue->informational, "informational" } };
        for (const auto& [value, label] : counts) {
            if (value) html << "; " << value << ' ' << label;
        }
        html << "</summary><div class=\"risk\"><strong>If left unchanged:</strong> "
             << escapeHtml(issue->impact.unchangedDetail) << "<br><strong>If fixed:</strong> "
             << escapeHtml(issue->impact.fixDetail) << "</div>";
        for (const auto& [folder, findings] : issue->albums) {
            std::set<fs::path> albumTracks;
            for (const auto* finding : findings) albumTracks.insert(finding->source);
            html << "<details><summary><a href=\"#" << albumAnchors[folder] << "\">"
                 << escapeHtml(folderName(folder)) << "</a> - " << tracksIn(folder, albumTracks.size())
                 << "</summary><ul>";
            for (const auto* finding : findings) {
                html << "<li><strong>" << escapeHtml(utf8(finding->source.filename())) << "</strong><br>"
                     << changeText(*finding);
                std::vector<std::string> others;
                for (const auto& key : issueKeysOf(trackFindings[finding->source])) {
                    if (key != issue->key) others.push_back(issueLink(key));
                }
                if (!others.empty()) {
                    html << "<br><small>This track also has: ";
                    for (std::size_t index = 0; index < others.size(); ++index) html << (index ? ", " : "") << others[index];
                    html << "</small>";
                }
                html << "</li>";
            }
            html << "</ul></details>";
        }
        html << "</details>\n";
    }

    html << "<h2>Albums by severity</h2><p class=\"note\">Only album folders with findings are listed.</p>";
    if (albumOrder.empty()) html << "<p>No album findings.</p>";
    for (const auto* album : albumOrder) {
        const auto* state = !preview && album->failed ? "Failed" : !preview && album->pending ? "Incomplete" : nullptr;
        html << "<details data-search-group=\"album\" id=\"" << album->anchor << "\"><summary>"
             << severityBadge(album->risk) << " <strong>" << escapeHtml(folderName(album->folder)) << "</strong> - ";
        if (state) html << "<strong>" << state << "</strong> - ";
        html << tracksIn(album->folder, album->tracks.size()) << " affected; " << album->issueKeys.size()
             << " issue(s)";
        if (album->multiIssueTracks) html << "; " << album->multiIssueTracks << " track(s) with multiple issues";
        html << "</summary><p>";
        if (preview) html << album->pending << " file(s) planned for repair, " << album->copied << " planned unchanged copies";
        else html << album->repaired << " repaired, " << album->copied << " copied unchanged, " << album->failed
                  << " failed, " << album->pending << " not attempted";
        html << ".</p><p><strong>Issues in this album</strong></p><ul>";
        for (const auto& key : album->issueKeys) {
            std::size_t affected = 0;
            for (const auto& track : album->tracks) {
                const auto& findings = trackFindings[track];
                affected += std::any_of(findings.begin(), findings.end(),
                    [&](const Finding* finding) { return keyOf(*finding) == key; });
            }
            html << "<li>" << issueLink(key) << " - " << tracksIn(album->folder, affected) << "</li>";
        }
        html << "</ul><p><strong>Affected tracks</strong></p><ul>";
        for (const auto& track : album->tracks) {
            const auto& findings = trackFindings[track];
            const auto keys = issueKeysOf(findings);
            html << "<li>" << severityBadge(trackRisk(findings)) << " <strong>" << escapeHtml(utf8(track.filename()))
                 << "</strong>";
            if (keys.size() > 1) html << " <small>(" << keys.size() << " issues)</small>";
            html << "<ul>";
            for (const auto& key : keys) {
                html << "<li>" << issueLink(key);
                for (const auto* finding : findings) {
                    if (keyOf(*finding) == key) html << "<br>" << changeText(*finding);
                }
                html << "</li>";
            }
            html << "</ul></li>";
        }
        html << "</ul>";
        if (!album->failedCopies.empty()) {
            html << "<p><strong>Files that failed to copy:</strong> ";
            for (std::size_t index = 0; index < album->failedCopies.size(); ++index) {
                html << (index ? ", " : "") << escapeHtml(utf8(album->failedCopies[index].filename()));
            }
            html << "</p>";
        }
        if (album->failed) {
            html << "<p>" << album->failed << " file(s) failed. See the run error and JSON file status.</p>";
        }
        html << "</details>\n";
    }
    html << R"HTML(</main>
<script>
const filter = document.getElementById('filter');
const matches = document.getElementById('matches');
const groups = Array.from(document.querySelectorAll('details[data-search-group]'));
const nested = Array.from(document.querySelectorAll('details:not([data-search-group])'));
filter.hidden = false;
filter.addEventListener('input', () => {
    const query = filter.value.trim().toLowerCase();
    let visible = 0;
    for (const group of groups) {
        group.hidden = !group.textContent.toLowerCase().includes(query);
        if (!group.hidden) ++visible;
        if (query) group.open = !group.hidden;
    }
    for (const item of nested) {
        item.hidden = query !== '' && !item.textContent.toLowerCase().includes(query);
        if (query) item.open = !item.hidden;
    }
    matches.textContent = `${visible} of ${groups.length} issues and albums shown`;
});
const reveal = () => {
    const target = location.hash && document.getElementById(location.hash.slice(1));
    if (!target) return;
    for (let element = target; element; element = element.parentElement) {
        if (element.tagName === 'DETAILS') { element.hidden = false; element.open = true; }
    }
    target.scrollIntoView();
};
window.addEventListener('hashchange', reveal);
reveal();
</script></body></html>
)HTML";
    return html.str();
}

bool writeReport(const fs::path& reportPath, std::string_view content, bool overwrite)
{
    const auto temporary = temporaryPath(reportPath);
    std::error_code ec;
    if (fs::exists(temporary, ec) || ec) return false;
    const bool verified = [&] {
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        if (!output) return false;
        output.write(content.data(), static_cast<std::streamsize>(content.size()));
        output.close();
        if (!output) return false;
        std::ifstream verify(temporary, std::ios::binary);
        const std::string actual{ std::istreambuf_iterator<char>(verify), std::istreambuf_iterator<char>() };
        return verify && actual == content;
    }();
    if (!verified || !MediaConversionTask::InstallOutputFile(temporary, reportPath, overwrite)) {
        fs::remove(temporary, ec);
        if (ec) spdlog::warn("Cannot remove repair report temporary '{}': {}", utf8(temporary), ec.message());
        return false;
    }
    return true;
}

bool writeSafeReport(SafeOutputTree& output, const fs::path& name,
    std::string_view content, bool overwrite)
{
    try {
        auto temporary = temporaryPath(name).filename();
        auto file = output.CreateOutputFile(temporary);
        file->Write(content.data(), content.size());
        file->Flush();
        const auto readBack = [&] {
            std::ifstream verify(file->VerificationPath(), std::ios::binary);
            const std::string actual{ std::istreambuf_iterator<char>(verify), std::istreambuf_iterator<char>() };
            return verify && actual == content;
        };
        if (!readBack() || !file->Install(name, overwrite)) return false;
        return readBack() && output.Validate();
    }
    catch (const std::exception& error) {
        spdlog::error("Cannot securely write repair report '{}': {}", utf8(name), error.what());
        return false;
    }
}
}

namespace AudioRepair
{
FindingImpact DescribeFindingImpact(const Finding& finding)
{
    using Risk = FindingImpact::Risk;
    if (finding.detectionOnly)
        return {Risk::Review, "Detection only", "The detected issue remains unchanged.",
            "The category was set to detect. No edit was authorized or verified."};
    if (finding.status == "manual-review" || finding.status == "unreadable") {
        return { Risk::Review, "Needs review",
            "If left unchanged, the reported defect or uncertainty remains; its effect depends on the affected reader.",
            "No automatic fix is proposed because a safe, standards-preserving edit could not be established." };
    }
    const auto& rule = finding.rule;
    if (finding.status == "informational")
        return {Risk::Low, "Information", "This observation alone does not establish corruption.", "No edit is proposed."};
    if (RepairIntegrity::CategoryOf(rule) == "integrity")
        return {Risk::Compatibility, "Stream integrity", "The discrepancy may affect strict readers or seeking.",
            "An output is installed only with frame, unchanged-byte and strict decoded-PCM proof."};
    if (rule == "mp3.redundant-id3v1") {
        return { Risk::Compatibility, "Compatibility caution",
            "Readers may display conflicting legacy values or select the wrong tag.",
            "Older players that read only ID3v1 may stop showing its fields." };
    }
    if (rule == "flac.leading-id3") {
        return { Risk::Compatibility, "Compatibility caution",
            "Some FLAC readers may ignore or reject the non-native leading tag.",
            "Readers that rely on the leading ID3 tag may no longer show its fields." };
    }
    if (rule == "flac.trailing-tags" || rule == "mp3.ape-lyrics3") {
        return { Risk::Compatibility, "Compatibility caution",
            "Readers may select a conflicting trailing or APE tag instead of the primary metadata.",
            "Readers that rely on the removed tag format may no longer show its fields." };
    }
    if (rule == "flac.multiple-comment-blocks") {
        return { Risk::Compatibility, "Compatibility caution",
            "FLAC requires at most one Vorbis comment block; readers may ignore extra blocks.",
            "An extra block is removed only when its fields and vendor string repeat the first block." };
    }
    if (rule == "flac.duplicate-comments") {
        return { Risk::Compatibility, "Compatibility caution",
            "Readers may show repeated values or choose one unpredictably.",
            "Removing an identical occurrence may alter the multiplicity of a multivalued field." };
    }
    if (rule == "flac.invalid-seektable") {
        return { Risk::Compatibility, "Compatibility caution",
            "The invalid table may cause poor seeking or be ignored by readers.",
            "Dropping seek points can make seeking slower; audio frames are unchanged." };
    }
    if (rule == "flac.picture-descriptor" || rule == "mp3.picture-mime") {
        return { Risk::Low, "Low metadata risk",
            "Incorrect picture descriptors may prevent some readers from displaying artwork.",
            "The descriptor is inferred from recognized image bytes; unusual or malformed images are left for review." };
    }
    if (rule == "mp3.duplicate-frames") {
        return { Risk::Low, "Low metadata risk",
            "Readers may show duplicate standard text fields.",
            "One byte-identical standard text frame is removed; other frame types and flagged frames are retained." };
    }
    if (rule == "mp3.duplicate-id3v2") {
        return { Risk::Compatibility, "Compatibility caution",
            "Readers may disagree about which leading tag to use.",
            "Older readers or offset-based chapter references may depend on the removed tag; chapter-bearing files are retained for review." };
    }
    if (rule == "flac.empty-comments" || rule == "mp3.empty-frames") {
        return { Risk::Low, "Low metadata risk",
            "Readers may display an empty field or treat it as missing.",
            "An empty field becomes absent; an MP3 tag's only frame is retained to avoid an empty tag." };
    }
    if (rule == "mp3.text-encoding") {
        return { Risk::Compatibility, "Compatibility caution",
            "A reader that does not support the stored encoding may display incorrect text.",
            "Text encoding changes while decoded text and the original tag size are preserved; tags that would need to grow are left unchanged." };
    }
    if (rule == "mp3.unsupported-id3-layout") {
        return { Risk::Review, "Needs review",
            "The tag could not be fully interpreted, so defects inside it may remain undetected.",
            "No change is made because unsupported headers, flags or frame layouts cannot be safely rewritten." };
    }
    if (rule == "mp3.stream-garbage") {
        return { Risk::Review, "Needs review",
            "Unexpected bytes may affect playback or indicate an incomplete or damaged stream.",
            "No bytes are removed automatically because they may be recoverable audio or unsupported metadata." };
    }
    return { Risk::Compatibility, "Compatibility caution",
        "The finding may affect metadata interpretation in some readers.",
        "Check the proposed edit with the players and tools you use." };
}

int Prepare(const fs::path& input, const fs::path& output, bool overwrite,
    const std::set<std::string>& rules, Plan& plan, std::size_t workers, bool dryRun,
    const RepairIntegrity::Categories& categories, const Jobs::JobBinding& job,
    const std::optional<CatalogCandidateFilter>& candidateFilter,
    const SourceFolderScope::Folders& excludedFolders, const SourceFolderScope::Folders& selectedPaths)
{
    spdlog::info("Repair source folder: '{}'.", utf8(input));
    plan = {};
    plan.rules = rules;
    plan.categories = categories;
    plan.workers = workers;
    plan.dryRun = dryRun;
    plan.selectedPaths = selectedPaths;
    if (!selectedPaths.empty()) {
        spdlog::info("Repair scope: {} selected file/album path(s). Unselected audio is not inspected; "
            "unchanged companion files in repaired folders may be copied.", selectedPaths.size());
    }
    if (candidateFilter) {
        plan.catalogCandidateFilter = *candidateFilter;
    }
    if (!dryRun) plan.job = job;
    const bool resuming = plan.job.resume && !plan.job.id.empty();
    std::optional<Jobs::JournalState> journal;
    if (resuming) journal = Jobs::LoadJournal(plan.job.id);
    if (workers == 0 || workers > 16) {
        spdlog::error("Repair workers must be between 1 and 16.");
        return -1;
    }
    std::error_code ec;
    try {
        if (PlatformUtils::IsLinkOrReparsePoint(input)) {
            spdlog::error("Repair source is a link or reparse point: '{}'.", utf8(input));
            return -1;
        }
    }
    catch (const fs::filesystem_error& error) {
        spdlog::error("Cannot inspect repair source '{}': {}", utf8(input), error.what());
        return -1;
    }
    plan.input = fs::absolute(input, ec).lexically_normal();
    if (ec || !fs::is_directory(plan.input, ec) || ec) {
        spdlog::error("Repair input is not a readable directory: '{}'.", utf8(input));
        return -1;
    }
    if (!selectedPaths.empty() && candidateFilter) {
        spdlog::error("Repair path selection cannot be combined with a catalog finding filter.");
        return -1;
    }
    if (std::set<fs::path>(selectedPaths.begin(), selectedPaths.end()).size() != selectedPaths.size()) {
        spdlog::error("Repair selection contains duplicate paths.");
        return -1;
    }
    for (const auto& relative : selectedPaths) {
        const auto generic = relative.generic_u8string();
        if (!SourceFolderScope::IsRelativeFolder(
            { reinterpret_cast<const char*>(generic.data()), generic.size() })) {
            spdlog::error("Repair selection must contain source-relative file or album paths.");
            return -1;
        }
        const auto path = plan.input / relative;
        const auto status = fs::symlink_status(path, ec);
        if (ec || (!fs::is_directory(status) &&
            (!fs::is_regular_file(status) || !RepairRules::IsSupportedFile(path)))) {
            spdlog::error("Selected repair path is missing, linked or unsupported: '{}'.", utf8(path));
            return -1;
        }
    }
    if (plan.catalogCandidateFilter) {
        auto& selectedPaths = plan.catalogCandidateFilter->paths;
        std::set<fs::path> normalizedPaths;
        for (const auto& selectedPath : selectedPaths) {
            const auto absolutePath = fs::absolute(selectedPath, ec).lexically_normal();
            if (ec || !isSameOrChildPath(absolutePath, plan.input) || absolutePath == plan.input) {
                spdlog::error("Catalog-guided repair contains a candidate outside its source root.");
                return -1;
            }
            normalizedPaths.insert(absolutePath);
        }
        selectedPaths = std::move(normalizedPaths);
        if (selectedPaths.empty()) {
            spdlog::error("Catalog-guided repair has no selected candidate files.");
            return -1;
        }
    }
    plan.output = fs::absolute(output, ec).lexically_normal();
    if (ec || plan.output.empty()) {
        spdlog::error("Cannot resolve repair output directory: {}", ec.message());
        return -1;
    }
    plan.overwrite = overwrite;
    const auto canonicalInput = fs::weakly_canonical(plan.input, ec);
    if (ec) {
        spdlog::error("Cannot resolve repair input: {}", ec.message());
        return -1;
    }
    const auto canonicalOutput = fs::weakly_canonical(plan.output, ec);
    if (ec || isSameOrChildPath(canonicalOutput, canonicalInput) ||
        isSameOrChildPath(canonicalInput, canonicalOutput)) {
        spdlog::error("Repair output overlaps its source library.");
        return -1;
    }

    const auto marker = plan.output / markerName;
    bool createdOutputDirectory = false;
    if (!dryRun && !plan.job.id.empty()) {
        const auto markerStatus = fs::symlink_status(marker, ec);
        if (markerStatus.type() == fs::file_type::not_found) ec.clear();
        if (ec) {
            spdlog::error("Cannot inspect repair in-progress marker '{}': {}", utf8(marker), ec.message());
            return -1;
        }
        if (resuming && !fs::is_directory(markerStatus)) {
            spdlog::error("Repair output '{}' no longer carries the in-progress marker of job {}; it cannot be "
                "resumed. Dismiss the job and start a new repair.", utf8(plan.output), plan.job.id);
            return -1;
        }
        if (!resuming && fs::exists(markerStatus)) {
            spdlog::error("Repair output '{}' contains in-progress marker '{}' from an earlier unfinished or failed "
                "run. Inspect that output and its repair-report.json, then move the output folder away or remove "
                "the marker before running again; overwrite does not clear it.", utf8(plan.output), utf8(marker));
            if (const auto unfinished = Jobs::FindByOutput(plan.output, "repair")) {
                spdlog::info("This output belongs to unfinished job {} ({}); continue it with: "
                    "AudioLibraryToolkit resume {}", unfinished->id, unfinished->status, unfinished->id);
            }
            return -1;
        }
        PlatformUtils::ScopedCurrentDirectory outputDirectory;
        bool owned = false;
        if (!outputDirectory.EnterValidatedDirectory(plan.output, plan.input, true, &owned)) return -1;
        createdOutputDirectory = owned;
        try {
            SafeOutputTree safeOutput(plan.output, canonicalInput);
            if (!resuming) safeOutput.CreateDirectoryExclusive(markerName);
            plan.markerPrepared = true;
            plan.jobRun = std::make_unique<Jobs::JobRun>();
            std::string jobError;
            if (!plan.jobRun->Begin(plan.job, "repair", plan.input, plan.output, 0, 0, jobError)) {
                spdlog::error("Cannot start job {}: {}", plan.job.id, jobError);
                if (!resuming) {
                    Jobs::RemoveMarkerJobFiles(marker);
                    safeOutput.RemoveDirectory(markerName);
                }
                plan.jobRun.reset();
                plan.markerPrepared = false;
                return -1;
            }
            plan.jobActivity = std::make_unique<Jobs::ScopedJobActivity>();
        }
        catch (const std::exception& exception) {
            spdlog::error("Cannot safely prepare repair output: {}", exception.what());
            return -1;
        }
    }

    std::size_t preparationPolls = 0;
    const auto pausePreparation = [&]() {
        if (!plan.jobRun || !plan.jobRun->Active()) return 0;
        if (Jobs::PauseController::Requested() == Jobs::PauseScope::None &&
            (++preparationPolls % 256 == 0)) {
            Jobs::CheckOutputResources(plan.output);
        }
        const auto scope = Jobs::PauseController::Requested();
        if (scope == Jobs::PauseScope::None) return 0;
        if (!plan.jobRun->Paused(Jobs::PauseController::Reason())) {
            spdlog::error("Cannot persist paused repair state; the output marker is retained for recovery.");
            return -1;
        }
        return PausedResult;
    };
    const auto recordSkippedSuspect = [&](const fs::path& source) {
        if (std::ranges::find(plan.skippedSuspects, source) == plan.skippedSuspects.end()) {
            plan.skippedSuspects.push_back(source);
            plan.findings.push_back({ source, "job.suspect", "manual-review", 1,
                "Skipped because this item was active when consecutive repair sessions stopped abnormally." });
        }
    };

    std::set<fs::path> affected;
    std::map<fs::path, FixList> repairSources;
    std::vector<fs::path> candidates;
    RepairProgress discovery("discovery", std::nullopt, "entries");
    std::set<fs::path> discoveredSelectedPaths;
    std::set<fs::path> matchedSelections;
    try {
        for (auto it = fs::recursive_directory_iterator(plan.input);
             it != fs::recursive_directory_iterator(); ++it) {
            const auto& entry = *it;
            if (const auto pause = pausePreparation(); pause != 0) return pause;
            discovery.Advance();
            if (SourceFolderScope::Excludes(excludedFolders, entry.path().lexically_relative(plan.input))) {
                it.disable_recursion_pending();
                continue;
            }
            if (PlatformUtils::IsLinkOrReparsePoint(entry.path())) {
                spdlog::error("Repair input contains a link or reparse point: '{}'.", utf8(entry.path()));
                return -1;
            }
            const auto status = entry.symlink_status();
            if (!fs::is_regular_file(status) || !RepairRules::IsSupportedFile(entry.path())) continue;
            const auto sourcePath = entry.path().lexically_normal();
            const auto relative = sourcePath.lexically_relative(plan.input);
            if (!selectedPaths.empty()) {
                bool selected = false;
                for (const auto& path : selectedPaths) {
                    if (SourceFolderScope::Excludes({ path }, relative)) {
                        matchedSelections.insert(path);
                        selected = true;
                    }
                }
                if (!selected) continue;
            }
            if (plan.catalogCandidateFilter &&
                !plan.catalogCandidateFilter->paths.contains(sourcePath)) continue;
            if (plan.catalogCandidateFilter) discoveredSelectedPaths.insert(sourcePath);
            const auto target = plan.output / entry.path().lexically_relative(plan.input);
            if (plan.job.skipSuspects && journal &&
                journal->suspects.contains(Jobs::ItemKey(plan.output, target))) {
                recordSkippedSuspect(entry.path());
                continue;
            }
            candidates.push_back(entry.path());
        }
    }
    catch (const fs::filesystem_error& exception) {
        spdlog::error("Cannot inspect repair input: {}", exception.what());
        return -1;
    }
    if (matchedSelections.size() != selectedPaths.size()) {
        spdlog::error("A selected repair path has no included supported audio files; review folder exclusions.");
        return -1;
    }
    if (plan.catalogCandidateFilter &&
        discoveredSelectedPaths.size() != plan.catalogCandidateFilter->paths.size()) {
        for (const auto& selectedPath : plan.catalogCandidateFilter->paths) {
            if (!discoveredSelectedPaths.contains(selectedPath)) {
                spdlog::error("Catalog-selected repair candidate is missing or no longer a supported audio file: '{}'.",
                    utf8(selectedPath.lexically_relative(plan.input)));
                return -1;
            }
        }
    }
    std::sort(candidates.begin(), candidates.end());
    discovery.Finish();
    if (plan.jobRun && plan.jobRun->Active() && !plan.jobRun->SetTotal(candidates.size())) {
        spdlog::error("Cannot persist repair preparation progress for job {}.", plan.job.id);
        return -1;
    }
    struct Inspection {
        std::vector<Finding> findings;
        FixList fixes;
        bool repair{ false };
        std::string sourceDigest, editDigest, originalMd5, decodedDigest;
        std::uint64_t frameSamples{}, declaredSamples{};
        std::vector<std::pair<std::uint64_t, std::uint64_t>> ranges;
        std::optional<RepairPcmProof> decoded;
    };
    std::vector<Inspection> inspections(candidates.size());
    std::atomic_bool stopPreparation{ false };
    RepairProgress inspectionProgress(categories.decode == RepairIntegrity::Mode::Detect ?
        "inspection and strict decode" : categories.integrity != RepairIntegrity::Mode::Off ?
        "structural inspection" : "inspection", candidates.size());
    try {
        BoundedTaskRunner::ForEach(candidates.size(), workers, [&](std::size_t index) {
            if (stopPreparation.load()) return;
            if (plan.jobRun && plan.jobRun->Active() &&
                Jobs::PauseController::Requested() != Jobs::PauseScope::None) {
                stopPreparation = true;
                return;
            }
            const auto& path = candidates[index];
            inspectionProgress.SetDetail("Inspecting files with up to " + std::to_string(workers) + " workers");
            const auto itemPath = utf8(path.lexically_relative(plan.input));
            inspectionProgress.SetSharedItem({ itemPath, "Inspecting (latest active file)",
                std::nullopt, std::nullopt, std::nullopt });
            DecodeAnalyzer::ScopedProgress decodeProgress([&](double fraction) {
                inspectionProgress.SetSharedItem({ itemPath, "Strict decode", std::nullopt, std::nullopt, fraction });
            });
            auto& inspection = inspections[index];
            try {
                std::error_code statError;
                const auto sizeBefore = fs::file_size(path, statError);
                const auto modifiedBefore = statError ? fs::file_time_type{} : fs::last_write_time(path, statError);
                const bool statBefore = !statError;
                const auto analysis = RepairRules::AnalyzeSelected(path, plan.rules, categories);
                inspection.decoded = analysis.decoded;
                for (const auto& finding : analysis.findings) {
                    inspection.findings.push_back({ path, finding.rule,
                        finding.fix ? "repairable" : finding.evidence && finding.evidence->informational ?
                            "informational" : "manual-review", finding.count, finding.detail, finding.evidence,
                            finding.proofStatus, finding.detectionOnly });
                }
                if (analysis.edit) {
                    if (analysis.edit->stream) {
                        inspection.sourceDigest = RepairRules::FileDigest(path);
                        inspection.editDigest = RepairRules::EditDigest(*analysis.edit->stream);
                        inspection.frameSamples = analysis.edit->stream->samples;
                        inspection.declaredSamples = analysis.edit->stream->declaredSamples;
                        inspection.originalMd5 = analysis.edit->stream->md5;
                        for (const auto& patch : analysis.edit->stream->patches)
                            inspection.ranges.emplace_back(patch.offset, patch.removeSize ? patch.removeSize : patch.before.size());
                    }
                    inspection.fixes = fixesOf(analysis);
                    inspection.repair = true;
                    if (analysis.decoded && statBefore && !categories.Legacy()) {
                        // Bind the strict decode to the exact bytes so execution can reuse it instead of decoding
                        // the unchanged source again.
                        auto digest = inspection.sourceDigest.empty() ? RepairRules::FileDigest(path) :
                            inspection.sourceDigest;
                        const auto sizeAfter = fs::file_size(path, statError);
                        const auto modifiedAfter = statError ? fs::file_time_type{} : fs::last_write_time(path, statError);
                        if (!statError && sizeAfter == sizeBefore && modifiedAfter == modifiedBefore)
                            inspection.decodedDigest = std::move(digest);
                    }
                }
            }
            catch (const std::exception& exception) {
                inspection.findings.push_back({ path, "unreadable", "unreadable", 1, exception.what() });
            }
            inspectionProgress.Advance();
        });
    }
    catch (const std::exception& exception) {
        spdlog::error("Cannot run repair inspections: {}", exception.what());
        return -1;
    }
    if (stopPreparation.load()) {
        if (const auto pause = pausePreparation(); pause != 0) return pause;
    }
    inspectionProgress.Finish();
    if (const auto pause = pausePreparation(); pause != 0) return pause;
    RepairProgress planning("planning", std::nullopt, "entries");
    plan.inspectedFiles = candidates.size();
    for (const auto& candidate : candidates) {
        if (const auto pause = pausePreparation(); pause != 0) return pause;
        ++plan.folderTracks[candidate.lexically_relative(plan.input).parent_path()];
    }
    for (std::size_t index = 0; index < candidates.size(); ++index) {
        auto& inspection = inspections[index];
        if (inspection.decoded) plan.decoded.emplace(candidates[index], std::move(*inspection.decoded));
        plan.findings.insert(plan.findings.end(), std::make_move_iterator(inspection.findings.begin()),
            std::make_move_iterator(inspection.findings.end()));
        if (inspection.repair) {
            auto folder = candidates[index].parent_path().lexically_relative(plan.input);
            if (folder == ".") folder.clear();
            affected.insert(std::move(folder));
            repairSources.emplace(candidates[index], std::move(inspection.fixes));
        }
    }

    const bool rootAffected = affected.contains(fs::path{});
    for (auto it = affected.begin(); it != affected.end();) {
        bool covered = rootAffected && !it->empty();
        for (auto parent = it->parent_path(); !covered && !parent.empty(); parent = parent.parent_path()) {
            if (affected.contains(parent)) {
                covered = true;
                break;
            }
        }
        if (covered) it = affected.erase(it);
        else ++it;
    }
    plan.repairedFolders.assign(affected.begin(), affected.end());

    std::set<fs::path> directories;
    try {
        for (const auto& folder : plan.repairedFolders) {
            if (const auto pause = pausePreparation(); pause != 0) return pause;
            const auto root = folder.empty() ? plan.input : plan.input / folder;
            directories.insert(folder);
            for (auto it = fs::recursive_directory_iterator(root);
                 it != fs::recursive_directory_iterator(); ++it) {
                const auto& entry = *it;
                if (const auto pause = pausePreparation(); pause != 0) return pause;
                planning.Advance();
                const auto relative = entry.path().lexically_relative(plan.input);
                if (SourceFolderScope::Excludes(excludedFolders, relative)) {
                    it.disable_recursion_pending();
                    continue;
                }
                if (PlatformUtils::IsLinkOrReparsePoint(entry.path())) {
                    spdlog::error("Affected repair folder contains a link or reparse point: '{}'.",
                        utf8(entry.path()));
                    return -1;
                }
                const auto status = entry.symlink_status();
                if (fs::is_directory(status)) {
                    directories.insert(relative);
                    continue;
                }
                if (!fs::is_regular_file(status)) {
                    spdlog::error("Affected repair folder contains a non-regular file: '{}'.", utf8(entry.path()));
                    return -1;
                }
                const auto target = plan.output / relative;
                if (plan.job.skipSuspects && journal &&
                    journal->suspects.contains(Jobs::ItemKey(plan.output, target))) {
                    recordSkippedSuspect(entry.path());
                    continue;
                }
                const auto size = entry.file_size(ec);
                if (ec) {
                    spdlog::error("Cannot inspect repair source '{}': {}", utf8(entry.path()), ec.message());
                    return -1;
                }
                const auto modified = entry.last_write_time(ec);
                if (ec) {
                    spdlog::error("Cannot inspect repair source '{}': {}", utf8(entry.path()), ec.message());
                    return -1;
                }
                if (!validateOutputDirectoryChain(plan.output, relative.parent_path(), canonicalInput, false)) {
                    return -1;
                }
                const auto canonicalTarget = fs::weakly_canonical(target, ec);
                if (ec || isSameOrChildPath(canonicalTarget, canonicalInput)) {
                    spdlog::error("Repair destination overlaps its source: '{}'.", utf8(target));
                    return -1;
                }
                const bool parentExists = fs::exists(target.parent_path(), ec);
                if (ec) {
                    spdlog::error("Cannot inspect repair destination directory '{}': {}",
                        utf8(target.parent_path()), ec.message());
                    return -1;
                }
                auto targetStatus = fs::file_status(fs::file_type::not_found);
                if (parentExists) {
                    targetStatus = fs::symlink_status(target, ec);
                    if (isMissingPathError(ec)) {
                        ec.clear();
                        targetStatus = fs::file_status(fs::file_type::not_found);
                    }
                    if (ec) {
                        spdlog::error("Cannot inspect repair destination '{}': {}", utf8(target), ec.message());
                        return -1;
                    }
                }
                if (fs::exists(targetStatus) && PlatformUtils::IsLinkOrReparsePoint(target)) {
                    spdlog::error("Repair destination is a link: '{}'.", utf8(target));
                    return -1;
                }
                const bool targetExists = fs::exists(targetStatus);
                bool resumedInstalled = false;
                bool replace = false;
                if (targetExists && resuming && fs::is_regular_file(targetStatus)) {
                    // Kept only when this job installed it and neither it nor its source changed since.
                    const auto found = journal->installed.find(Jobs::ItemKey(plan.output, target));
                    std::error_code evidenceError;
                    resumedInstalled = found != journal->installed.end() &&
                        found->second.source == Jobs::ItemKey(plan.input, entry.path()) &&
                        found->second.sourceModified == Jobs::FileTimeValue(modified) &&
                        fs::file_size(target, evidenceError) == found->second.size && !evidenceError &&
                        Jobs::FileTimeValue(fs::last_write_time(target, evidenceError)) == found->second.modified &&
                        !evidenceError;
                    replace = !resumedInstalled;
                }
                if (targetExists && !resumedInstalled && !replace) {
                    if (!overwrite) {
                        plan.conflicts.push_back(target);
                    }
                    else if (!fs::is_regular_file(targetStatus)) {
                        spdlog::error("Repair destination is not a regular file: '{}'.", utf8(target));
                        return -1;
                    }
                }
                const auto fixes = repairSources.find(entry.path());
                const bool repair = fixes != repairSources.end();
                plan.files.push_back({ entry.path(), target, {}, size, modified, repair,
                    repair ? fixes->second : FixList{}, resumedInstalled ? "installed" : "not-attempted" });
                plan.files.back().temporary = temporaryPath(target);
                plan.files.back().replace = replace;
                if (resumedInstalled) ++plan.resumedFiles;
                if (repair && !categories.Legacy()) {
                    const auto idx = std::lower_bound(candidates.begin(), candidates.end(), entry.path()) - candidates.begin();
                    plan.files.back().sourceDigest = inspections[idx].sourceDigest;
                    plan.files.back().decodedDigest = inspections[idx].decodedDigest;
                    plan.files.back().editDigest = inspections[idx].editDigest;
                    plan.files.back().originalMd5 = inspections[idx].originalMd5;
                    plan.files.back().frameSamples = inspections[idx].frameSamples;
                    plan.files.back().declaredSamples = inspections[idx].declaredSamples;
                    plan.files.back().editRanges = inspections[idx].ranges;
                    plan.files.back().proof.status = inspections[idx].ranges.empty() ? "not-required" : "pending";
                }
            }
        }
    }
    catch (const fs::filesystem_error& exception) {
        spdlog::error("Cannot prepare affected repair folders: {}", exception.what());
        return -1;
    }
    std::sort(plan.files.begin(), plan.files.end(), [](const PlannedFile& left, const PlannedFile& right) {
        return left.source < right.source;
    });

    for (const auto& directory : directories) {
        const auto target = plan.output / directory;
        if (!validateOutputDirectoryChain(plan.output, directory, canonicalInput, false)) return -1;
        const bool createdForThisJob = directory.empty() && createdOutputDirectory;
        if (fs::exists(target, ec) && !createdForThisJob &&
            (!overwrite || !fs::is_directory(target, ec) || ec) &&
            !(resuming && fs::is_directory(target, ec) && !ec)) {
            plan.conflicts.push_back(target);
        }
        if (ec) {
            spdlog::error("Cannot inspect repair directory destination: {}", ec.message());
            return -1;
        }
    }
    for (const auto* name : { reportName, summaryName }) {
        const auto report = plan.output / name;
        const auto matchesReport = [&](const fs::path& target) {
            return samePathComponent(target.lexically_relative(plan.output), fs::path(name));
        };
        if (std::any_of(plan.files.begin(), plan.files.end(),
                [&](const PlannedFile& file) { return matchesReport(file.target); }) ||
            std::any_of(directories.begin(), directories.end(),
                [&](const fs::path& directory) { return matchesReport(plan.output / directory); })) {
            spdlog::error("Repair output would copy a file or folder over the reserved report '{}'.", name);
            return -1;
        }
        const auto destination = fs::symlink_status(report, ec);
        if (destination.type() == fs::file_type::not_found) ec.clear();
        if (ec) {
            spdlog::error("Cannot inspect repair report destination '{}': {}", utf8(report), ec.message());
            return -1;
        }
        if (fs::exists(destination) && (!overwrite || !fs::is_regular_file(destination)) &&
            !(resuming && fs::is_regular_file(destination))) {
            plan.conflicts.push_back(report);
        }
    }
    if (resuming && plan.resumedFiles > 0) {
        spdlog::info("Resuming job {}: {} of {} file(s) already installed and verified unchanged.",
            plan.job.id, plan.resumedFiles, plan.files.size());
    }
    if (plan.jobRun && plan.jobRun->Active() &&
        !plan.jobRun->SetTotal(plan.files.size(), plan.resumedFiles)) {
        spdlog::error("Cannot persist repair preparation results for job {}.", plan.job.id);
        return -1;
    }
    if (const auto pause = pausePreparation(); pause != 0) return pause;
    planning.Finish();
    return 0;
}

int PrintDryRunReport(const Plan& plan)
{
    std::cout << reportJson(plan, "dry-run", {}) << '\n' << std::flush;
    if (!std::cout) {
        spdlog::error("Cannot write the dry-run report.");
        return 1;
    }
    const bool attention = std::any_of(plan.findings.begin(), plan.findings.end(),
        [](const Finding& finding) { return finding.status == "manual-review" || finding.status == "unreadable"; });
    return attention ? 1 : 0;
}

bool WritePreviewReports(const std::vector<Plan>& plans)
{
    if (plans.empty()) return true;
    std::error_code ec;
    auto root = fs::temp_directory_path(ec);
    if (!ec) root = fs::absolute(root, ec);
    if (ec) {
        spdlog::error("Cannot locate a directory for repair previews: {}", ec.message());
        return false;
    }
    if (root.has_relative_path() && root.filename().empty()) root = root.parent_path();

    PlatformUtils::ScopedCurrentDirectory directory;
    // A system temporary directory may contain a library, but the new preview must be outside it.
    if (!directory.EnterValidatedDirectory(root, plans.front().input, false, nullptr,
            /*allowSourceAncestor=*/true)) return false;
    const auto canonicalRoot = fs::canonical(root, ec);
    if (ec || !directory.IsAnchored(root)) {
        spdlog::error("Cannot validate the repair preview directory.");
        return false;
    }
    for (const auto& plan : plans) {
        const auto source = fs::canonical(plan.input, ec);
        if (ec || isSameOrChildPath(canonicalRoot, source)) {
            spdlog::error("Cannot save repair previews: temporary directory overlaps a source library or its path cannot be verified.");
            return false;
        }
    }

    for (const auto& plan : plans) {
        auto name = temporaryPath("repair-preview.html").filename();
#ifdef _WIN32
        name.replace_extension(".preview.html");
#else
        name.replace_extension(".preview");
        if (::mkdir(directory.ResolvePath(name).c_str(), S_IRWXU) != 0) {
            spdlog::error("Cannot reserve private repair preview directory '{}'.", utf8(root / name));
            return false;
        }
        name /= "repair-preview.html";
#endif
        if (!writeReport(directory.ResolvePath(name), summaryHtml(plan, "preview", {}, true), false)) {
#ifndef _WIN32
            fs::remove(directory.ResolvePath(name.parent_path()), ec);
#endif
            spdlog::error("Cannot save repair preview '{}'. No repairs were started.", utf8(root / name));
            return false;
        }
        spdlog::info("Repair preview: '{}'.", utf8(root / name));
    }
    return directory.Restore();
}

bool ReportDestinationConflicts(const Plan& plan)
{
    if (plan.conflicts.empty()) return false;
    spdlog::error("Repair output folder '{}' has {} existing destination conflict(s). "
        "Choose a different OutDirectory/--output-dir, or explicitly enable overwrite if replacement is intended.",
        utf8(plan.output), plan.conflicts.size());
    std::string details = "Repair destination conflicts under '" + utf8(plan.output) + "':";
    for (const auto& conflict : plan.conflicts) {
        details += "\n    Existing: " + utf8(conflict);
    }
    if (RunLogging::RecordError(details)) {
        spdlog::error("Full conflict paths are in the session log: {}",
            utf8(*RunLogging::CurrentLogPath()));
    } else {
        spdlog::error("Detailed conflict paths are unavailable: enable file logging (LogLevel 0-4) "
            "and ensure the session log can be created.");
    }
    return true;
}

int Execute(Plan& plan, std::size_t* repaired, std::size_t* copied)
{
    if (plan.dryRun) {
        spdlog::error("A dry-run plan cannot be executed.");
        return -1;
    }

    if (ReportDestinationConflicts(plan)) {
        if (!plan.job.resume && plan.jobRun && plan.jobRun->Active() &&
            !plan.jobRun->Finished("abandoned")) {
            spdlog::error("Could not discard the unused repair job state; its marker is retained for recovery.");
        }
        spdlog::error("No repair was started; source files and existing outputs are unchanged.");
        return -1;
    }
    if (repaired) *repaired = 0;
    if (copied) *copied = 0;
    bool owned = false;
    PlatformUtils::ScopedCurrentDirectory outputDirectory;
    if (!outputDirectory.EnterValidatedDirectory(plan.output, plan.input, true, &owned)) {
        return -1;
    }
    (void)owned;
    std::error_code ec;
    const auto canonicalSource = fs::weakly_canonical(plan.input, ec);
    if (ec) {
        spdlog::error("Cannot validate repair source before execution: {}", ec.message());
        return -1;
    }
    // Persistent job state (pause/resume, crash recovery); inactive when the plan has no job id.
    const bool resuming = plan.job.resume && !plan.job.id.empty();
    Jobs::JobRun localJobRun;
    auto& jobRun = plan.jobRun ? *plan.jobRun : localJobRun;
    std::optional<Jobs::ScopedJobActivity> activity;
    std::unique_ptr<SafeOutputTree> safeOutput;
    bool adoptingMarker = false;
    try {
        safeOutput = std::make_unique<SafeOutputTree>(plan.output, canonicalSource);
        std::error_code markerError;
        adoptingMarker = resuming && fs::is_directory(plan.output / markerName, markerError) && !markerError;
        if (!adoptingMarker && !plan.markerPrepared) safeOutput->CreateDirectoryExclusive(markerName);
    }
    catch (const std::exception& exception) {
        spdlog::error("Cannot safely prepare repair output: {}", exception.what());
        return -1;
    }
    {
        // The journal and lock live inside the marker; the lock is held before an adopted marker's
        // temporaries are touched.
        std::string jobError;
        if (!jobRun.Active() &&
            !jobRun.Begin(plan.job, "repair", plan.input, plan.output, plan.files.size(), plan.resumedFiles, jobError)) {
            spdlog::error("Cannot start job {}: {}", plan.job.id, jobError);
            if (!adoptingMarker && !plan.markerPrepared) {
                Jobs::RemoveMarkerJobFiles(plan.output / markerName);
                try {
                    safeOutput->RemoveDirectory(markerName);
                }
                catch (const std::exception& exception) {
                    spdlog::warn("Cannot remove the unused repair marker: {}", exception.what());
                }
            }
            return -1;
        }
        if (jobRun.Active() && !plan.jobActivity) activity.emplace();
    }
    try {
        std::error_code markerError;
        if (adoptingMarker) {
            // Resume adopts the marker of the interrupted session and discards its abandoned temporaries.
            std::size_t removedTemporaries = 0;
            for (auto it = fs::recursive_directory_iterator(plan.output,
                     fs::directory_options::skip_permission_denied, markerError);
                 !markerError && it != fs::recursive_directory_iterator(); it.increment(markerError)) {
                std::error_code entryError;
                const auto name = it->path().filename().string();
                if (it->is_regular_file(entryError) && !entryError && name.starts_with(".afc-repair-") &&
                    name.ends_with(".tmp") && fs::remove(it->path(), entryError) && !entryError) {
                    ++removedTemporaries;
                }
            }
            if (removedTemporaries > 0) {
                spdlog::info("Removed {} temporary file(s) left by the interrupted session.", removedTemporaries);
            }
        }
        for (const auto& file : plan.files) {
            safeOutput->EnsureDirectory(file.target.lexically_relative(plan.output).parent_path());
        }
    }
    catch (const std::exception& exception) {
        spdlog::error("Cannot safely prepare repair output: {}", exception.what());
        jobRun.Abort();
        return -1;
    }
    for (const auto& file : plan.files) {
        if (!file.repair || file.status != "installed") continue;
        for (auto& finding : plan.findings) {
            if (finding.source == file.source && finding.status == "repairable") finding.status = "repaired";
        }
    }
    const auto journalItem = [&](const PlannedFile& file, bool failed) {
        if (!jobRun.Active()) return;
        const auto key = Jobs::ItemKey(plan.output, file.target);
        if (failed) {
            jobRun.Log().Failed(key);
        }
        else {
            Jobs::InstalledEntry entry;
            entry.source = Jobs::ItemKey(plan.input, file.source);
            entry.sourceModified = Jobs::FileTimeValue(file.modified);
            std::error_code statError;
            entry.size = fs::file_size(file.target, statError);
            if (!statError) entry.modified = Jobs::FileTimeValue(fs::last_write_time(file.target, statError));
            // Without full evidence the file is simply repaired again on resume.
            if (statError) return;
            jobRun.Log().Installed(key, entry);
        }
        jobRun.Progress(key, failed);
    };

    spdlog::info("Repair source folder: '{}'.", utf8(plan.input));
    std::string error;
    struct StagedFile {
        std::optional<RepairRules::Edit> edit;
        std::string error;
        std::unique_ptr<SafeOutputFile> output;
    };
    fs::path currentAlbum;
    std::vector<std::size_t> pending;
    for (std::size_t index = 0; index < plan.files.size(); ++index) {
        if (plan.files[index].status != "installed") pending.push_back(index);
    }
    // Albums (source folders) with a file claimed in this session: an album-scope pause lets them finish.
    std::set<fs::path> startedAlbums;
    bool paused = false;
    RepairProgress execution("installation", plan.files.size(), "verified files installed");
    // Files installed by earlier sessions keep the original total, so a resume does not restart at 0%.
    execution.AddResumed(plan.files.size() - pending.size());
    for (std::size_t next = 0; next < pending.size() && error.empty();) {
        std::vector<std::size_t> batch;
        if (jobRun.Active()) {
            if (Jobs::PauseController::Requested() == Jobs::PauseScope::None) {
                Jobs::CheckOutputResources(plan.output);
            }
            const auto scope = Jobs::PauseController::Requested();
            if (scope != Jobs::PauseScope::None) {
                // Album scope completes the albums already started; any other scope stops at this batch boundary.
                while (scope == Jobs::PauseScope::Album && batch.size() < plan.workers &&
                       next + batch.size() < pending.size() &&
                       startedAlbums.contains(plan.files[pending[next + batch.size()]].source.parent_path())) {
                    batch.push_back(pending[next + batch.size()]);
                }
                if (batch.empty()) {
                    paused = true;
                    break;
                }
            }
        }
        while (batch.empty() || (Jobs::PauseController::Requested() == Jobs::PauseScope::None &&
               batch.size() < plan.workers && next + batch.size() < pending.size())) {
            batch.push_back(pending[next + batch.size()]);
        }
        next += batch.size();
        const auto count = batch.size();
        std::vector<StagedFile> staged(count);
        for (std::size_t index = 0; index < count; ++index) {
            const auto& file = plan.files[batch[index]];
            startedAlbums.insert(file.source.parent_path());
            if (jobRun.Active()) jobRun.Log().Started(Jobs::ItemKey(plan.output, file.target));
            if (file.repair && file.source.parent_path() != currentAlbum) {
                currentAlbum = file.source.parent_path();
                spdlog::info("Repairing album folder: {}", utf8(currentAlbum));
            }
        }
        try {
            BoundedTaskRunner::ForEach(count, plan.workers, [&](std::size_t index) {
                auto& file = plan.files[batch[index]];
                execution.SetDetail("Staging with up to " + std::to_string(plan.workers) + " workers");
                const auto itemPath = utf8(file.source.lexically_relative(plan.input));
                std::string decodeStage = "Strict source decode";
                execution.SetSharedItem({ itemPath, "Staging (latest active file)",
                    std::nullopt, std::nullopt, std::nullopt });
                DecodeAnalyzer::ScopedProgress decodeProgress([&](double fraction) {
                    execution.SetSharedItem({ itemPath, decodeStage, std::nullopt, std::nullopt, fraction });
                });
                auto& result = staged[index];
                file.status = "processing";
                const auto relative = file.target.lexically_relative(plan.output);
                const auto temporary = file.temporary.lexically_relative(plan.output);
                if (relative.empty() || temporary.empty() || *relative.begin() == ".." || *temporary.begin() == "..") {
                    result.error = "repair destination escaped its output directory";
                    return;
                }
                std::error_code fileError;
                if (PlatformUtils::IsLinkOrReparsePoint(file.source)) {
                    result.error = "repair source became a link or reparse point: " + utf8(file.source);
                    return;
                }
                const auto sourceSize = fs::file_size(file.source, fileError);
                if (fileError) {
                    result.error = "cannot inspect repair source: " + utf8(file.source) + ": " + fileError.message();
                    return;
                }
                const auto sourceModified = fs::last_write_time(file.source, fileError);
                if (fileError || sourceSize != file.size || sourceModified != file.modified) {
                    result.error = "source changed after repair preview: " + utf8(file.source);
                    return;
                }
                try {
                    if (file.repair) {
                        spdlog::info("Checking repair candidate: {}", utf8(file.source.lexically_relative(plan.input)));
                        std::string currentDigest;
                        const RepairPcmProof* knownDecode = nullptr;
                        if (!file.decodedDigest.empty()) {
                            if (const auto known = plan.decoded.find(file.source); known != plan.decoded.end()) {
                                currentDigest = RepairRules::FileDigest(file.source);
                                if (currentDigest != file.decodedDigest) {
                                    result.error = "source changed after repair preview: " + utf8(file.source);
                                    return;
                                }
                                knownDecode = &known->second;
                            }
                        }
                        auto analysis = RepairRules::AnalyzeSelected(file.source, plan.rules, plan.categories, knownDecode);
                        if (!analysis.edit || fixesOf(analysis) != file.fixes) {
                            result.error = "repair finding changed after preview: " + utf8(file.source);
                            return;
                        }
                        result.edit = std::move(analysis.edit);
                        if (result.edit->stream) {
                            std::vector<std::pair<std::uint64_t, std::uint64_t>> ranges;
                            for (const auto& patch : result.edit->stream->patches)
                                ranges.emplace_back(patch.offset, patch.removeSize ? patch.removeSize : patch.before.size());
                            if (currentDigest.empty()) currentDigest = RepairRules::FileDigest(file.source);
                            if (ranges != file.editRanges || RepairRules::EditDigest(*result.edit->stream) != file.editDigest ||
                                currentDigest != file.sourceDigest) {
                                result.error = "Source or edit regions changed after structural inspection.";
                                return;
                            }
                            const bool reuseDecode = knownDecode && result.edit->stream->flac;
                            if (reuseDecode) {
                                spdlog::info("Repair proof: reusing the strict source decode from inspection for '{}' "
                                    "(source SHA-256 unchanged).", utf8(file.source));
                            }
                            else {
                                spdlog::info("Repair proof: strict source decode for '{}'.", utf8(file.source));
                                execution.SetSharedItem({ itemPath, decodeStage, std::nullopt, std::nullopt, std::nullopt });
                            }
                            if (!RepairRules::PrepareProof(file.source, *result.edit->stream, file.proof,
                                    reuseDecode ? knownDecode : nullptr)) {
                                result.error = file.proof.error;
                                return;
                            }
                        }
                        result.output = safeOutput->CreateOutputFile(temporary);
                        RepairRules::Write(file.source, *result.edit, [&](const char* data, std::size_t size) {
                            result.output->Write(data, size);
                        });
                        result.output->Flush();
                        std::string verificationError;
                        if (!RepairRules::Verify(file.source, result.output->VerificationPath(),
                                *result.edit, plan.rules, verificationError)) {
                            result.error = "repair verification failed for '" + utf8(file.source) + "': " + verificationError;
                            if (result.edit->stream) {
                                file.proof.status = "failed";
                                file.proof.error = verificationError;
                            }
                        } else if (result.edit->stream) {
                            spdlog::info("Repair proof: strict staged decode for '{}'.", utf8(file.source));
                            decodeStage = "Strict staged decode";
                            execution.SetSharedItem({ itemPath, decodeStage, std::nullopt, std::nullopt, std::nullopt });
                            if (!RepairRules::VerifyProof(result.output->VerificationPath(), *result.edit->stream, file.proof))
                                result.error = file.proof.error;
                        }
                    }
                    else {
                        result.output = safeOutput->CreateOutputFile(temporary);
                        result.output->CopyFrom(file.source);
                        result.output->Flush();
                        if (!PreservationAudit::VerifyCopy(file.source, result.output->VerificationPath())) {
                            result.error = "unchanged file copy verification failed: " + utf8(file.source);
                        }
                    }
                }
                catch (const std::exception& exception) {
                    result.error = "cannot stage '" + utf8(file.source) + "': " + exception.what();
                }
            });
        }
        catch (const std::exception& exception) {
            error = "cannot run repair workers: " + std::string(exception.what());
        }
        for (std::size_t index = 0; index < count && error.empty(); ++index) {
            auto& file = plan.files[batch[index]];
            auto& result = staged[index];
            if (!result.error.empty()) {
                file.status = "failed";
                error = result.error;
                if (!file.editRanges.empty()) {
                    if (file.proof.status != "refused") file.proof.status = "failed";
                    file.proof.error = error;
                    for (auto& f : plan.findings) if (f.source == file.source && f.status == "repairable") {
                        f.status = "manual-review";
                        f.proofStatus = file.proof.status;
                        f.detail += " Not installed: " + error;
                    }
                }
                break;
            }
            bool outputValid = false;
            try {
                outputValid = safeOutput->Validate();
            }
            catch (const std::exception& exception) {
                file.status = "failed";
                error = "cannot validate repair output directory before installation: " +
                    utf8(file.target.parent_path()) + ": " + exception.what();
                break;
            }
            if (!outputValid || !result.output) {
                file.status = "failed";
                error = "repair output directory changed before installation: " + utf8(file.target.parent_path());
                break;
            }
            try {
                if (!file.editRanges.empty()) execution.SetDetail("Installing verified output: " + utf8(file.target.filename()));
                if (!file.sourceDigest.empty() && RepairRules::FileDigest(file.source) != file.sourceDigest) {
                    file.status = "failed";
                    file.proof.status = "failed";
                    error = file.proof.error = "Source changed before verified output installation.";
                    break;
                }
                if (!result.output->Install(file.target.filename(), plan.overwrite || file.replace)) {
                    file.status = "failed";
                    error = "cannot install verified repair output: " + utf8(file.target);
                    break;
                }
            }
            catch (const fs::filesystem_error& exception) {
                file.status = "failed";
                error = "cannot install verified repair output '" + utf8(file.target) + "': " +
                    exception.code().message();
                break;
            }
            catch (const std::exception& exception) {
                file.status = "failed";
                error = "cannot install verified repair output '" + utf8(file.target) + "': " + exception.what();
                break;
            }
            const auto installed = result.output->VerificationPath();
            if (file.repair) {
                std::string verificationError;
                if (!RepairRules::Verify(file.source, installed, *result.edit, plan.rules, verificationError)) {
                    file.status = "failed";
                    error = "installed repair verification failed: " + verificationError;
                    break;
                }
                for (auto& finding : plan.findings) {
                    if (finding.source != file.source) continue;
                    if (finding.status == "repairable") finding.status = "repaired";
                    else if (finding.rule == "decode.strict" && result.edit->stream && result.edit->stream->suffixOnly &&
                        file.proof.status == "passed" && file.proof.source && !file.proof.source->clean) {
                        finding.status = "informational";
                        finding.proofStatus = "passed";
                        finding.detail += " The source failed; removing the verified suffix resolved the error in the installed output.";
                    }
                    else if (result.edit->stream && result.edit->stream->authenticatedRecovery &&
                        file.proof.status == "passed" &&
                        ((finding.rule == "container.unsupported" && result.edit->stream->recoveredEnvelope) ||
                         (finding.rule == "decode.strict" && file.proof.source && !file.proof.source->clean) ||
                         (finding.rule == "flac.invalid-comments" && std::ranges::any_of(file.fixes,
                             [](const auto& fix) { return fix.first == "flac.recover-comment-count"; }) &&
                             finding.detail.starts_with("Vorbis comment block is malformed") && finding.count == 1))) {
                        finding.status = "informational";
                        finding.proofStatus = "passed";
                        finding.detail += " This finding describes the original only; the installed FLAC passed recovery verification.";
                    }
                }
                if (repaired) ++*repaired;
                spdlog::info("Repaired '{}' ({}); {}.",
                    utf8(file.source.lexically_relative(plan.input)), describeFixes(file.fixes),
                    result.edit->stream ? "file bytes changed; decoded PCM was verified unchanged" :
                        "audio bytes are unchanged (no decode/re-encode)");
            }
            else {
                if (!PreservationAudit::VerifyCopy(file.source, installed)) {
                    file.status = "failed";
                    error = "installed unchanged file verification failed: " + utf8(file.source);
                    break;
                }
                if (copied) ++*copied;
            }
            file.status = "installed";
            journalItem(file, false);
            execution.Advance();
        }
        for (std::size_t index = 0; index < count; ++index) {
            auto& file = plan.files[batch[index]];
            staged[index].output.reset();
            if (file.status == "processing") file.status = "not-attempted";
            if (file.status == "failed") journalItem(file, true);
        }
    }
    execution.Finish(error.empty() && !paused);
    if (paused && error.empty()) {
        const auto reason = Jobs::PauseController::Reason();
        bool reportOk = false;
        try {
            reportOk = outputDirectory.IsAnchored(plan.output) && safeOutput->Validate() &&
                writeSafeReport(*safeOutput, reportName, reportJson(plan, "paused", ""), true) &&
                writeSafeReport(*safeOutput, summaryName, summaryHtml(plan, "paused", ""), true);
        }
        catch (const std::exception& exception) {
            spdlog::error("Cannot write the paused repair report: {}", exception.what());
        }
        if (!reportOk) spdlog::warn("The paused repair report could not be written or verified.");
        if (!jobRun.Paused(reason)) {
            spdlog::error("Cannot persist paused repair state; the output marker is retained for recovery.");
            return -1;
        }
        const auto done = std::count_if(plan.files.begin(), plan.files.end(),
            [](const PlannedFile& file) { return file.status == "installed"; });
        spdlog::warn("Repair paused ({}): {} of {} files installed; output '{}' keeps its in-progress marker.",
            reason, done, plan.files.size(), utf8(plan.output));
        if (reason == "low-disk-space") {
            spdlog::warn("Free space on the output drive is below {} MiB.", Jobs::MinimumFreeBytes / (1024 * 1024));
        }
        else if (reason == "output-unavailable") {
            spdlog::warn("The output folder is no longer reachable; reconnect the drive before resuming.");
        }
        spdlog::info("Resume with: AudioLibraryToolkit resume {}", plan.job.id);
        return PausedResult;
    }
    RepairProgress finalization("finalization");

    const bool attention = std::any_of(plan.findings.begin(), plan.findings.end(),
        [](const Finding& finding) { return finding.status == "manual-review" || finding.status == "unreadable"; });
    for (const auto& finding : plan.findings) {
        if (finding.status == "manual-review" || finding.status == "unreadable") {
            spdlog::warn("Repair finding [{}] {} '{}': {}", finding.status, finding.rule,
                utf8(finding.source.lexically_relative(plan.input)), finding.detail);
        }
    }
    const auto reportStatus = !error.empty() ? "failed" :
        attention ? "completed-with-findings" : plan.files.empty() ? "no-repairs-needed" : "completed";
    bool outputAnchored = false;
    try {
        outputAnchored = outputDirectory.IsAnchored(plan.output) && safeOutput->Validate();
    }
    catch (const std::exception& exception) {
        if (error.empty()) error = exception.what();
    }
    if (!outputAnchored) {
        if (error.empty()) error = "repair output directory changed during execution";
    }
    else if (!writeSafeReport(*safeOutput, reportName, reportJson(plan, reportStatus, error), plan.overwrite || resuming)) {
        spdlog::error("Cannot write or verify repair report '{}'.", utf8(plan.output / reportName));
        if (error.empty()) error = "cannot write or verify repair report";
    }
    else if (!writeSafeReport(*safeOutput, summaryName, summaryHtml(plan, reportStatus, error), plan.overwrite || resuming)) {
        spdlog::error("Cannot write or verify repair summary '{}'; JSON report: '{}'.",
            utf8(plan.output / summaryName), utf8(plan.output / reportName));
        if (error.empty()) error = "cannot write or verify repair summary";
    }
    else {
        spdlog::info("Repair summary: '{}'.", utf8(plan.output / summaryName));
    }
    bool markerRemoved = false;
    if (error.empty() && outputDirectory.IsAnchored(plan.output)) {
        try {
            safeOutput->Validate();
            if (!jobRun.Finished("completed")) {
                error = "cannot persist terminal job state";
            }
            else {
                safeOutput->RemoveDirectory(markerName);
                markerRemoved = true;
            }
        }
        catch (const std::exception& exception) {
            error = exception.what();
        }
    }
    if (error.empty() && outputDirectory.IsAnchored(plan.output) && markerRemoved) {
        if (attention) {
            spdlog::warn("Repair completed with findings requiring review; report '{}'.", utf8(plan.output / reportName));
            return 1;
        }
        spdlog::info("Repair completed: {} repaired, {} copied; report '{}'.",
            repaired ? *repaired : 0, copied ? *copied : 0, utf8(plan.output / reportName));
        finalization.Finish();
        return 0;
    }
    if (error.empty()) {
        error = ec ? ec.message() : "repair output directory changed during execution";
    }
    spdlog::error("Repair failed: {}; output and in-progress marker retained at '{}'.",
        error, utf8(plan.output));
    jobRun.Abort();
    if (!plan.job.id.empty()) {
        spdlog::info("After fixing the cause, continue with: AudioLibraryToolkit resume {}", plan.job.id);
    }
    return -1;
}
}
