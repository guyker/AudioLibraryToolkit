#include "JobJournal.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <limits>
#include <random>
#include <sstream>
#include <string_view>
#include <system_error>
#include <vector>

#ifdef _WIN32
#include <share.h>
#include <windows.h>
#else
#include <csignal>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>
#include <spdlog/spdlog.h>

#include "CommonUtils.h"
#include "PlatformUtils.h"

namespace Jobs {
namespace {
namespace fs = std::filesystem;

bool usesScanCheckpoint(std::string_view operation)
{
    return operation == "scan" || operation == "catalog";
}

// Job files may sit in a marker near MAX_PATH inside the output tree.
fs::path native(const fs::path& path)
{
#ifdef _WIN32
    return fs::path(PlatformUtils::WindowsLongPath(path));
#else
    return path;
#endif
}

std::atomic_int g_scope{ 0 };
std::mutex g_reasonMutex;
std::string g_reason;
std::atomic_int g_activeDepth{ 0 };
std::atomic_int g_interrupts{ 0 };
std::mutex g_jobStartedMutex;
std::function<void(const JobRecord&, bool)> g_jobStarted;

std::string utf8(const fs::path& path) { return CommonUtils::path_to_utf8(path); }

std::uint32_t crc32(std::string_view text)
{
    static const auto table = [] {
        std::array<std::uint32_t, 256> values{};
        for (std::uint32_t index = 0; index < 256; ++index) {
            auto value = index;
            for (int bit = 0; bit < 8; ++bit) value = (value & 1) ? 0xEDB88320u ^ (value >> 1) : value >> 1;
            values[index] = value;
        }
        return values;
    }();
    std::uint32_t crc = 0xFFFFFFFFu;
    for (const unsigned char ch : text) crc = table[(crc ^ ch) & 0xFF] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

std::string hex32(std::uint32_t value)
{
    char buffer[9];
    std::snprintf(buffer, sizeof buffer, "%08x", value);
    return buffer;
}

fs::path jobsDirectory() { return StateDirectory() / "jobs"; }
fs::path jobDirectory(const std::string& id) { return jobsDirectory() / CommonUtils::path_from_utf8(id); }

bool validId(const std::string& id)
{
    return !id.empty() && id.size() <= 96 && std::all_of(id.begin(), id.end(), [](unsigned char ch) {
        return std::isalnum(ch) || ch == '-' || ch == '_';
    });
}

std::int64_t steadySeconds()
{
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::string stringMember(const rapidjson::Value& object, const char* name)
{
    const auto member = object.FindMember(name);
    return member != object.MemberEnd() && member->value.IsString() ? member->value.GetString() : std::string{};
}

std::uint64_t uintMember(const rapidjson::Value& object, const char* name)
{
    const auto member = object.FindMember(name);
    return member != object.MemberEnd() && member->value.IsUint64() ? member->value.GetUint64() : 0;
}

std::int64_t intMember(const rapidjson::Value& object, const char* name)
{
    const auto member = object.FindMember(name);
    return member != object.MemberEnd() && member->value.IsInt64() ? member->value.GetInt64() : 0;
}

template <typename Writer>
void writeRecord(Writer& writer, const JobRecord& record, bool derived)
{
    writer.StartObject();
    const auto text = [&](const char* name, const std::string& value) {
        writer.Key(name);
        writer.String(value.c_str(), static_cast<rapidjson::SizeType>(value.size()));
    };
    text("jobId", record.id);
    text("operation", record.operation);
    text("state", record.state);
    text("input", record.input);
    text("output", record.output);
    text("fingerprint", record.fingerprint);
    if (!derived && !record.catalogReservation.empty()) text("catalogReservation", record.catalogReservation);
    text("created", record.created);
    text("updated", record.updated);
    text("pauseReason", record.pauseReason);
    text("lastItem", record.lastItem);
    writer.Key("pid"); writer.Uint64(record.pid);
    writer.Key("sessions"); writer.Uint64(record.sessions);
    writer.Key("total"); writer.Uint64(record.total);
    writer.Key("completed"); writer.Uint64(record.completed);
    writer.Key("failed"); writer.Uint64(record.failed);
    writer.Key("failedItems");
    writer.StartArray();
    for (const auto& item : record.failedItems) writer.String(item.c_str());
    writer.EndArray();
    writer.Key("retryItems");
    writer.StartArray();
    for (const auto& item : record.retryItems) writer.String(item.c_str());
    writer.EndArray();
    writer.Key("invocation");
    rapidjson::Document invocation;
    if (!record.invocation.empty() && !invocation.Parse(record.invocation.c_str()).HasParseError() &&
        invocation.IsObject()) {
        invocation.Accept(writer);
    }
    else {
        writer.StartObject();
        writer.EndObject();
    }
    if (derived) {
        text("status", record.status);
        writer.Key("suspects");
        writer.StartArray();
        for (const auto& suspect : record.suspects) {
            writer.String(suspect.c_str(), static_cast<rapidjson::SizeType>(suspect.size()));
        }
        writer.EndArray();
    }
    writer.EndObject();
}

std::optional<JobRecord> parseRecord(const std::string& text)
{
    rapidjson::Document document;
    if (document.Parse(text.c_str()).HasParseError() || !document.IsObject()) return std::nullopt;
    JobRecord record;
    record.id = stringMember(document, "jobId");
    record.operation = stringMember(document, "operation");
    record.state = stringMember(document, "state");
    record.input = stringMember(document, "input");
    record.output = stringMember(document, "output");
    record.fingerprint = stringMember(document, "fingerprint");
    record.catalogReservation = stringMember(document, "catalogReservation");
    record.created = stringMember(document, "created");
    record.updated = stringMember(document, "updated");
    record.pauseReason = stringMember(document, "pauseReason");
    record.lastItem = stringMember(document, "lastItem");
    record.pid = uintMember(document, "pid");
    record.sessions = static_cast<std::size_t>(uintMember(document, "sessions"));
    record.total = static_cast<std::size_t>(uintMember(document, "total"));
    record.completed = static_cast<std::size_t>(uintMember(document, "completed"));
    record.failed = static_cast<std::size_t>(uintMember(document, "failed"));
    const auto readItems = [&](const char* name, std::vector<std::string>& items) {
        const auto member = document.FindMember(name);
        if (member == document.MemberEnd()) return true;
        if (!member->value.IsArray()) return false;
        for (const auto& value : member->value.GetArray()) {
            if (!value.IsString()) return false;
            items.emplace_back(value.GetString(), value.GetStringLength());
        }
        return true;
    };
    if (!readItems("failedItems", record.failedItems) || !readItems("retryItems", record.retryItems))
        return std::nullopt;
    if (const auto invocation = document.FindMember("invocation");
        invocation != document.MemberEnd() && invocation->value.IsObject()) {
        rapidjson::StringBuffer buffer;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
        invocation->value.Accept(writer);
        record.invocation = buffer.GetString();
    }
    if (!validId(record.id)) return std::nullopt;
    return record;
}

bool readFile(const fs::path& path, std::string& content)
{
#ifdef _WIN32
    const HANDLE file = CreateFileW(native(path).c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 ||
        static_cast<unsigned long long>(size.QuadPart) >
            static_cast<unsigned long long>((std::numeric_limits<std::size_t>::max)())) {
        CloseHandle(file);
        return false;
    }
    content.resize(static_cast<std::size_t>(size.QuadPart));
    std::size_t offset = 0;
    while (offset < content.size()) {
        const auto chunk = static_cast<DWORD>((std::min<std::size_t>)(content.size() - offset, 1u << 20));
        DWORD read = 0;
        if (!ReadFile(file, content.data() + offset, chunk, &read, nullptr) || read == 0) {
            CloseHandle(file);
            content.clear();
            return false;
        }
        offset += read;
    }
    CloseHandle(file);
    return true;
#else
    std::ifstream input(native(path), std::ios::binary);
    if (!input) return false;
    std::ostringstream buffer;
    buffer << input.rdbuf();
    content = buffer.str();
    return static_cast<bool>(input) || input.eof();
#endif
}

bool writeFileAtomic(const fs::path& path, const std::string& content)
{
    std::error_code ec;
    auto temporary = path;
    temporary += ".tmp";
    {
        std::ofstream output(native(temporary), std::ios::binary | std::ios::trunc);
        output << content;
        output.flush();
        if (!output) {
            spdlog::warn("Cannot write job state '{}'.", utf8(temporary));
            return false;
        }
    }
    fs::rename(native(temporary), native(path), ec);
    if (ec) {
        spdlog::warn("Cannot save job state '{}': {}", utf8(path), ec.message());
        fs::remove(native(temporary), ec);
        return false;
    }
    return true;
}

// Journal location of a registered job; the registry record names its operation and output.
fs::path journalDirectoryOf(const std::string& id)
{
    std::string content;
    if (readFile(jobDirectory(id) / "job.json", content)) {
        if (const auto record = parseRecord(content); record && record->id == id) {
            return JournalDirectory(record->operation, CommonUtils::path_from_utf8(record->output), id);
        }
    }
    return jobDirectory(id);
}

constexpr const char* runIdentityName = "run.json";

std::string markerJobId(const fs::path& marker)
{
    std::string content;
    rapidjson::Document document;
    if (!readFile(marker / runIdentityName, content) || document.Parse(content.c_str()).HasParseError() ||
        !document.IsObject()) {
        return {};
    }
    return stringMember(document, "jobId");
}

void derive(JobRecord& record)
{
    if (IsRunning(record.id)) {
        record.status = "running";
        return;
    }
    if (record.state == "failed-items") {
        record.status = "failed-items";
        return;
    }
    std::error_code ec;
    // A scan publishes nothing before it completes; it stays resumable from its checkpoint (or from scratch).
    const auto marker = CommonUtils::path_from_utf8(record.output) / MarkerName(record.operation);
    if (!usesScanCheckpoint(record.operation) && !fs::is_directory(marker, ec)) {
        record.status = "stale";
        return;
    }
    record.status = record.state == "paused" ? "paused" : record.state == "failed" ? "failed" : "interrupted";
    // Only two consecutive abnormal sessions can produce suspects. Gracefully stopped jobs need
    // no journal replay for discovery, reservation checks or dismissal, regardless of library size.
    if (record.status == "interrupted" && record.sessions >= 2) {
        const auto journal = LoadJournal(record.id);
        record.suspects.assign(journal.suspects.begin(), journal.suspects.end());
    }
}

#ifdef _WIN32
BOOL WINAPI consoleHandler(DWORD type)
{
    if ((type != CTRL_C_EVENT && type != CTRL_BREAK_EVENT) || g_activeDepth.load() == 0) return FALSE;
    const int count = ++g_interrupts;
    if (count >= 3) return FALSE;
    const char* message = count == 1
        ? "\nPause requested: finishing the current album. Press Ctrl+C again to pause after the current file.\n"
        : "\nPause requested: finishing the current file. Press Ctrl+C again to stop immediately.\n";
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_ERROR_HANDLE), message, static_cast<DWORD>(std::strlen(message)), &written, nullptr);
    PauseController::Request(count == 1 ? PauseScope::Album : PauseScope::Item, "user");
    return TRUE;
}
#else
void signalHandler(int)
{
    if (g_activeDepth.load() == 0) {
        std::signal(SIGINT, SIG_DFL);
        std::raise(SIGINT);
        return;
    }
    const int count = ++g_interrupts;
    if (count >= 3) _exit(130);
    const char* message = count == 1
        ? "\nPause requested: finishing the current album. Press Ctrl+C again to pause after the current file.\n"
        : "\nPause requested: finishing the current file. Press Ctrl+C again to stop immediately.\n";
    [[maybe_unused]] auto written = ::write(STDERR_FILENO, message, std::strlen(message));
    // Only lock-free state is touched here; the reason is fixed for interrupts.
    int expected = g_scope.load();
    const int wanted = count == 1 ? static_cast<int>(PauseScope::Album) : static_cast<int>(PauseScope::Item);
    while (expected < wanted && !g_scope.compare_exchange_weak(expected, wanted)) {}
}
#endif
}

const char* PauseScopeKey(PauseScope scope)
{
    switch (scope) {
    case PauseScope::Album: return "album";
    case PauseScope::Item: return "item";
    case PauseScope::Immediate: return "immediate";
    default: return "none";
    }
}

std::optional<PauseScope> ParsePauseScope(const std::string& key)
{
    if (key == "album") return PauseScope::Album;
    if (key == "item") return PauseScope::Item;
    return std::nullopt;
}

void PauseController::Request(PauseScope scope, const std::string& reason)
{
    int expected = g_scope.load();
    const int wanted = static_cast<int>(scope);
    while (expected < wanted && !g_scope.compare_exchange_weak(expected, wanted)) {}
    std::lock_guard lock(g_reasonMutex);
    if (g_reason.empty() || expected < wanted) g_reason = reason;
}

PauseScope PauseController::Requested() { return static_cast<PauseScope>(g_scope.load()); }

std::string PauseController::Reason()
{
    std::lock_guard lock(g_reasonMutex);
    if (g_reason.empty() && g_scope.load() != 0) return "user";
    return g_reason;
}

void PauseController::Reset()
{
    g_scope = 0;
    g_interrupts = 0;
    std::lock_guard lock(g_reasonMutex);
    g_reason.clear();
}

void PauseController::InstallInterruptHandler()
{
    static std::once_flag once;
    std::call_once(once, [] {
#ifdef _WIN32
        SetConsoleCtrlHandler(consoleHandler, TRUE);
#else
        struct sigaction action {};
        action.sa_handler = signalHandler;
        sigemptyset(&action.sa_mask);
        sigaction(SIGINT, &action, nullptr);
#endif
    });
}

ScopedJobActivity::ScopedJobActivity()
{
    PauseController::InstallInterruptHandler();
    ++g_activeDepth;
#ifdef _WIN32
    SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);
#endif
}

ScopedJobActivity::~ScopedJobActivity()
{
#ifdef _WIN32
    SetThreadExecutionState(ES_CONTINUOUS);
#endif
    if (--g_activeDepth == 0) PauseController::Reset();
}

bool CheckOutputResources(const fs::path& output)
{
    std::error_code ec;
    if (!fs::is_directory(output, ec)) {
        PauseController::Request(PauseScope::Item, "output-unavailable");
        return false;
    }
    const auto space = fs::space(output, ec);
    if (!ec && space.available < MinimumFreeBytes) {
        PauseController::Request(PauseScope::Item, "low-disk-space");
        return false;
    }
    return true;
}

fs::path StateDirectory()
{
#ifdef _WIN32
    if (const DWORD overrideLength = GetEnvironmentVariableW(L"AUDIOLIBRARYTOOLKIT_STATE_DIR", nullptr, 0);
        overrideLength > 1) {
        std::vector<wchar_t> value(overrideLength);
        const DWORD copied = GetEnvironmentVariableW(L"AUDIOLIBRARYTOOLKIT_STATE_DIR", value.data(), overrideLength);
        if (copied > 0 && copied < overrideLength) return fs::path(value.data());
    }
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
    if (length > 1) {
        std::vector<wchar_t> value(length);
        const DWORD copied = GetEnvironmentVariableW(L"LOCALAPPDATA", value.data(), length);
        if (copied > 0 && copied < length) return fs::path(value.data()) / L"AudioLibraryToolkit";
    }
#else
    if (const char* overridden = std::getenv("AUDIOLIBRARYTOOLKIT_STATE_DIR"); overridden && *overridden)
        return fs::path(overridden);
    const char* stateHome = std::getenv("XDG_STATE_HOME");
    if (stateHome != nullptr && *stateHome != '\0') return fs::path(stateHome) / "AudioLibraryToolkit";
    const char* home = std::getenv("HOME");
    if (home != nullptr && *home != '\0') return fs::path(home) / ".local" / "state" / "AudioLibraryToolkit";
#endif
    std::error_code ec;
    auto temporary = fs::temp_directory_path(ec);
    if (ec) throw fs::filesystem_error("Cannot locate the job state directory", ec);
    return temporary / "AudioLibraryToolkit";
}

std::string NowUtc()
{
    const auto time = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm utc{};
#ifdef _WIN32
    gmtime_s(&utc, &time);
#else
    gmtime_r(&time, &utc);
#endif
    char buffer[32];
    std::strftime(buffer, sizeof buffer, "%Y-%m-%dT%H:%M:%SZ", &utc);
    return buffer;
}

std::string NewJobId(const std::string& operation)
{
    const auto time = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm utc{};
#ifdef _WIN32
    gmtime_s(&utc, &time);
#else
    gmtime_r(&time, &utc);
#endif
    char stamp[20];
    std::strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &utc);
    std::random_device device;
    char suffix[8];
    std::snprintf(suffix, sizeof suffix, "%04x", static_cast<unsigned>(device() & 0xFFFF));
    return operation + "-" + stamp + "-" + suffix;
}

std::string Fingerprint(const std::string& text)
{
    std::uint64_t hash = 1469598103934665603ull;
    for (const unsigned char ch : text) {
        hash ^= ch;
        hash *= 1099511628211ull;
    }
    char buffer[17];
    std::snprintf(buffer, sizeof buffer, "%016llx", static_cast<unsigned long long>(hash));
    return buffer;
}

fs::path ScanCheckpointDirectory(const std::string& id)
{
    return jobDirectory(id) / "scan-checkpoint";
}

void SetJobStartedHandler(std::function<void(const JobRecord&, bool)> handler)
{
    std::lock_guard lock(g_jobStartedMutex);
    g_jobStarted = std::move(handler);
}

const char* MarkerName(const std::string& operation)
{
    return operation == "repair" ? ".repair-in-progress" : ".conversion-in-progress";
}

fs::path JournalDirectory(const std::string& operation, const fs::path& output, const std::string& id)
{
    if (usesScanCheckpoint(operation) || output.empty()) return jobDirectory(id);
    return output / MarkerName(operation);
}

void RemoveMarkerJobFiles(const fs::path& marker)
{
    for (const char* name : { runIdentityName, "journal.jsonl", "lock", "run.json.tmp" }) {
        std::error_code ec;
        fs::remove(native(marker / name), ec);
        if (ec) spdlog::warn("Cannot remove job state '{}': {}", utf8(marker / name), ec.message());
    }
}

std::string RecordJson(const JobRecord& record)
{
    rapidjson::StringBuffer buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    writeRecord(writer, record, true);
    return buffer.GetString();
}

bool SaveRecord(const JobRecord& record)
{
    if (!validId(record.id)) return false;
    std::error_code ec;
    const auto directory = jobDirectory(record.id);
    fs::create_directories(directory, ec);
    if (ec) {
        spdlog::warn("Cannot create job state directory '{}': {}", utf8(directory), ec.message());
        return false;
    }
    rapidjson::StringBuffer buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    writeRecord(writer, record, false);
    return writeFileAtomic(directory / "job.json", buffer.GetString());
}

std::optional<JobRecord> LoadRecord(const std::string& id)
{
    if (!validId(id)) return std::nullopt;
    std::string content;
    if (!readFile(jobDirectory(id) / "job.json", content)) return std::nullopt;
    auto record = parseRecord(content);
    if (!record || record->id != id) return std::nullopt;
    derive(*record);
    return record;
}

std::vector<JobRecord> ListRecords()
{
    std::vector<JobRecord> records;
    std::error_code ec;
    const auto root = jobsDirectory();
    if (!fs::is_directory(root, ec)) return records;
    for (fs::directory_iterator entry(root, ec), end; !ec && entry != end; entry.increment(ec)) {
        if (!entry->is_directory(ec)) continue;
        if (auto record = LoadRecord(utf8(entry->path().filename()))) records.push_back(std::move(*record));
    }
    std::sort(records.begin(), records.end(), [](const JobRecord& left, const JobRecord& right) {
        return left.updated > right.updated;
    });
    return records;
}

std::optional<JobRecord> FindByOutput(const fs::path& output, const std::string& operation)
{
    std::error_code ec;
    const auto wanted = fs::weakly_canonical(output, ec);
    for (auto& record : ListRecords()) {
        if (record.operation != operation || record.status == "failed-items" || record.status == "stale") continue;
        const auto recorded = fs::weakly_canonical(CommonUtils::path_from_utf8(record.output), ec);
        if (!ec && recorded == wanted) return record;
    }
    return std::nullopt;
}

bool IsRunning(const std::string& id)
{
    if (!validId(id)) return false;
    const auto lock = native(journalDirectoryOf(id) / "lock");
#ifdef _WIN32
    HANDLE handle = CreateFileW(lock.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_SHARING_VIOLATION;
    CloseHandle(handle);
    return false;
#else
    const int descriptor = ::open(lock.c_str(), O_RDWR | O_CLOEXEC);
    if (descriptor < 0) return false;
    const bool held = ::flock(descriptor, LOCK_EX | LOCK_NB) != 0 && errno == EWOULDBLOCK;
    ::close(descriptor);
    return held;
#endif
}

namespace {
class ScopedJobLock
{
public:
    ~ScopedJobLock() { Close(); }

    bool Open(const fs::path& path, std::string& error)
    {
#ifdef _WIN32
        _handle = CreateFileW(native(path).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
            FILE_ATTRIBUTE_NORMAL, nullptr);
        if (_handle == INVALID_HANDLE_VALUE) {
            error = GetLastError() == ERROR_SHARING_VIOLATION ? "the job is running in another process"
                : "cannot lock job state '" + utf8(path) + "'";
            return false;
        }
#else
        _descriptor = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        if (_descriptor < 0 || ::flock(_descriptor, LOCK_EX | LOCK_NB) != 0) {
            error = errno == EWOULDBLOCK ? "the job is running in another process"
                : "cannot lock job state '" + utf8(path) + "'";
            Close();
            return false;
        }
#endif
        return true;
    }

    void Close()
    {
#ifdef _WIN32
        if (_handle != INVALID_HANDLE_VALUE) {
            CloseHandle(_handle);
            _handle = INVALID_HANDLE_VALUE;
        }
#else
        if (_descriptor >= 0) {
            ::flock(_descriptor, LOCK_UN);
            ::close(_descriptor);
            _descriptor = -1;
        }
#endif
    }

private:
#ifdef _WIN32
    HANDLE _handle{ INVALID_HANDLE_VALUE };
#else
    int _descriptor{ -1 };
#endif
};

bool lockCatalogReservations(ScopedJobLock& lock, std::string& error)
{
    const auto root = jobsDirectory();
    std::error_code ec;
    fs::create_directories(native(root), ec);
    if (ec) {
        error = "cannot create the catalog reservation directory: " + ec.message();
        return false;
    }
    if (!lock.Open(root / "catalog-reservations.lock", error)) {
        error = "catalog reservation registry is busy or unavailable (a catalog job or duplicate copy may be "
            "acquiring it); retry after it releases the lock: " + error;
        return false;
    }
    return true;
}

bool checkCatalogReservations(const std::vector<CatalogReservationTarget>& targets,
    const std::string& ownJob, bool includeOverlappingRoots, std::string& error)
{
    const auto isAncestor = [](const fs::path& ancestor, fs::path child) {
        for (; !child.empty();) {
            std::error_code ec;
            if (fs::equivalent(native(ancestor), native(child), ec)) return true;
            const auto parent = child.parent_path();
            if (parent == child) break;
            child = parent;
        }
        return false;
    };
    std::error_code ec;
    for (fs::directory_iterator entry(native(jobsDirectory()), ec), end; !ec && entry != end;
         entry.increment(ec)) {
        if (!entry->is_directory(ec)) {
            if (ec) break;
            continue;
        }
        const auto id = utf8(entry->path().filename());
        if (id == ownJob) continue;
        const auto other = LoadRecord(id);
        if (!other || other->operation != "catalog" ||
            (other->status != "running" && other->status != "paused" && other->status != "interrupted")) continue;
        const auto previousRoot = CommonUtils::path_from_utf8(other->input);
        for (const auto& target : targets) {
            std::error_code identityError;
            if ((!target.key.empty() && target.key == other->catalogReservation) ||
                previousRoot == target.root ||
                fs::equivalent(native(previousRoot), native(target.root), identityError) ||
                (includeOverlappingRoots &&
                    (isAncestor(previousRoot, target.root) || isAncestor(target.root, previousRoot)))) {
                error = "catalog source is reserved by job " + other->id + "; resume or dismiss that job first";
                return false;
            }
        }
    }
    if (ec) {
        error = "cannot inspect catalog reservations: " + ec.message();
        return false;
    }
    return true;
}

bool removeRecordContents(const std::string& id, bool keepLock, std::string& error)
{
    const auto directory = jobDirectory(id);
    std::error_code ec;
    if (!keepLock) {
        fs::remove_all(native(directory), ec);
    }
    else {
        std::vector<fs::path> entries;
        for (fs::directory_iterator entry(native(directory), ec), end; !ec && entry != end;
             entry.increment(ec)) {
            if (entry->path().filename() != "lock") entries.push_back(entry->path());
        }
        for (const auto& entry : entries) {
            if (ec) break;
            fs::remove_all(entry, ec);
            if (ec) break;
        }
    }
    if (ec) {
        error = ec.message();
        return false;
    }
    return true;
}
}

void WithCatalogCopyLease(const std::vector<CatalogReservationTarget>& targets,
    const std::function<void()>& copy)
{
    if (targets.empty()) throw std::runtime_error("Duplicate copy has no trusted catalog reservation targets.");
    ScopedJobLock lock;
    std::string error;
    if (!lockCatalogReservations(lock, error) || !checkCatalogReservations(targets, {}, true, error)) {
        throw std::runtime_error("Cannot start duplicate copy: " + error);
    }
    copy();
}

bool RemoveRecord(const std::string& id, std::string& error)
{
    if (!validId(id)) {
        error = "invalid job id";
        return false;
    }
    const auto record = LoadRecord(id);
    const auto lockDirectory = record
        ? JournalDirectory(record->operation, CommonUtils::path_from_utf8(record->output), id)
        : jobDirectory(id);
    std::error_code ec;
    const bool hasLockDirectory = fs::is_directory(native(lockDirectory), ec);
    if (ec == std::errc::no_such_file_or_directory) ec.clear();
    if (hasLockDirectory && !ec) {
        ScopedJobLock lock;
        if (!lock.Open(lockDirectory / "lock", error)) return false;
        if (!removeRecordContents(id, lockDirectory == jobDirectory(id), error)) return false;
        lock.Close();
        if (lockDirectory == jobDirectory(id)) {
            fs::remove_all(native(jobDirectory(id)), ec);
            if (ec) {
                error = ec.message();
                return false;
            }
        }
        return true;
    }
    if (ec) {
        error = ec.message();
        return false;
    }
    fs::remove_all(native(jobDirectory(id)), ec);
    if (ec) error = ec.message();
    return !ec;
}

std::int64_t FileTimeValue(const fs::file_time_type& time)
{
    return static_cast<std::int64_t>(time.time_since_epoch().count());
}

std::string ItemKey(const fs::path& root, const fs::path& path)
{
    const auto key = path.lexically_relative(root).generic_u8string();
    return std::string(key.begin(), key.end());
}

JournalState LoadJournal(const std::string& id, bool includeScanRecords,
    const std::function<void(const std::string&, const rapidjson::Value&)>& scanVisitor)
{
    JournalState state;
    if (!validId(id)) return state;
    struct Session {
        std::set<std::string> started;
        std::set<std::string> done;
        bool ended{ false };
    };
    std::vector<Session> sessions;
    const auto processLine = [&](std::string line, bool last) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        rapidjson::Document event;
        if (line.size() < 10 || line[8] != ' ' ||
            line.compare(0, 8, hex32(crc32(std::string_view(line).substr(9)))) != 0 ||
            event.Parse(line.c_str() + 9).HasParseError() || !event.IsObject()) {
            // A torn final line is the expected result of a crash mid-append; earlier damage is skipped.
            if (last) state.tornTail = true;
            return;
        }
        const auto type = stringMember(event, "e");
        if (type == "session") {
            sessions.emplace_back();
            return;
        }
        if (sessions.empty()) sessions.emplace_back();
        auto& session = sessions.back();
        const auto source = stringMember(event, "s");
        if (type == "start") {
            session.started.insert(source);
            state.lastStarted = source;
        }
        else if (type == "installed") {
            const auto target = stringMember(event, "t");
            InstalledEntry entry{ source, uintMember(event, "size"), intMember(event, "mt"), intMember(event, "smt") };
            state.installed[target] = entry;
            state.failed.erase(target);
            session.done.insert(target);
        }
        else if (type == "failed") {
            state.failed.insert(source);
            session.done.insert(source);
        }
        else if (type == "scanned" && event.HasMember("record") && event["record"].IsObject()) {
            if (scanVisitor) scanVisitor(source, event["record"]);
            if (includeScanRecords) {
                rapidjson::StringBuffer buffer;
                rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
                event["record"].Accept(writer);
                state.scanned[source] = buffer.GetString();
            }
            session.done.insert(source);
        }
        else if (type == "end") {
            session.ended = true;
        }
    };
    std::optional<std::string> lastLine;
#ifdef _WIN32
    const auto path = native(journalDirectoryOf(id) / "journal.jsonl");
    HANDLE input = CreateFileW(path.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (input == INVALID_HANDLE_VALUE) return state;
    struct CloseInput {
        HANDLE handle;
        ~CloseInput() { CloseHandle(handle); }
    } closeInput{ input };
    std::string partial;
    std::array<char, 65536> buffer{};
    for (;;) {
        DWORD read = 0;
        if (!ReadFile(input, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr)) {
            return {};
        }
        if (read == 0) break;
        std::string_view chunk(buffer.data(), read);
        while (!chunk.empty()) {
            const auto newline = chunk.find('\n');
            if (newline == std::string_view::npos) {
                partial.append(chunk);
                break;
            }
            partial.append(chunk.substr(0, newline));
            chunk.remove_prefix(newline + 1);
            if (lastLine) processLine(std::move(*lastLine), false);
            lastLine = std::move(partial);
            partial.clear();
        }
    }
    if (!partial.empty()) {
        if (lastLine) processLine(std::move(*lastLine), false);
        processLine(std::move(partial), true);
    }
    else if (lastLine) {
        processLine(std::move(*lastLine), true);
    }
#else
    std::ifstream input(native(journalDirectoryOf(id) / "journal.jsonl"), std::ios::binary);
    if (!input) return state;
    std::string line;
    while (std::getline(input, line)) {
        if (lastLine) processLine(std::move(*lastLine), false);
        lastLine = std::move(line);
    }
    if (lastLine) processLine(std::move(*lastLine), input.eof());
#endif
    state.sessions = sessions.size();
    for (const auto& session : sessions) {
        if (!session.ended) ++state.interruptedSessions;
    }
    const auto inFlight = [](const Session& session) {
        std::set<std::string> result;
        for (const auto& source : session.started) {
            if (!session.done.contains(source)) result.insert(source);
        }
        return result;
    };
    if (sessions.size() >= 2 && !sessions.back().ended && !sessions[sessions.size() - 2].ended) {
        const auto latest = inFlight(sessions.back());
        for (const auto& source : inFlight(sessions[sessions.size() - 2])) {
            if (latest.contains(source)) state.suspects.insert(source);
        }
    }
    return state;
}

Journal::Journal() = default;

Journal::~Journal() { Close(); }

bool Journal::IsOpen() const { return _file != nullptr; }

bool Journal::Open(const std::string& id, const fs::path& directory, std::string& error)
{
    Close();
    if (!validId(id)) {
        error = "invalid job id";
        return false;
    }
    std::error_code ec;
    if (!fs::is_directory(native(directory), ec)) {
        error = "job state directory '" + utf8(directory) + "' does not exist";
        return false;
    }
    const auto lock = native(directory / "lock");
#ifdef _WIN32
    HANDLE handle = CreateFileW(lock.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        error = GetLastError() == ERROR_SHARING_VIOLATION ? "the job is already running in another process"
            : "cannot lock job state '" + utf8(lock) + "'";
        return false;
    }
    _lock = handle;
    _file = _wfsopen(native(directory / "journal.jsonl").c_str(), L"ab", _SH_DENYNO);
#else
    _lock = ::open(lock.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (_lock < 0 || ::flock(_lock, LOCK_EX | LOCK_NB) != 0) {
        error = errno == EWOULDBLOCK ? "the job is already running in another process"
            : "cannot lock job state '" + utf8(lock) + "'";
        if (_lock >= 0) ::close(_lock);
        _lock = -1;
        return false;
    }
    _file = std::fopen((directory / "journal.jsonl").c_str(), "ab");
#endif
    if (!_file) {
        error = "cannot open job journal in '" + utf8(directory) + "'";
        Close();
        return false;
    }
    // A crash may leave an unterminated tail. Separate it from the next session so that a second
    // pause/crash does not concatenate the new session event onto a damaged line.
    {
        std::ifstream tail(native(directory / "journal.jsonl"), std::ios::binary | std::ios::ate);
        if (tail && tail.tellg() > 0) {
            tail.seekg(-1, std::ios::end);
            if (tail.get() != '\n') {
                if (std::fputc('\n', _file) == EOF || std::fflush(_file) != 0) {
                    error = "cannot repair job journal tail in '" + utf8(directory) + "'";
                    Close();
                    return false;
                }
            }
        }
    }
    _id = id;
    return true;
}

bool Journal::Append(const std::string& json)
{
    std::lock_guard lock(_mutex);
    if (!_file) return false;
    const auto line = hex32(crc32(json)) + " " + json + "\n";
    if (std::fwrite(line.data(), 1, line.size(), _file) != line.size() || std::fflush(_file) != 0) {
        spdlog::error("Cannot persist job {} journal; stopping at the next safe point. "
            "Resume may need to repeat the current item.", _id);
        PauseController::Request(PauseScope::Immediate, "job-state-write-failed");
        return false;
    }
    return true;
}

namespace {
std::string event(const char* type, std::initializer_list<std::pair<const char*, std::string>> strings,
    std::initializer_list<std::pair<const char*, std::int64_t>> numbers = {})
{
    rapidjson::StringBuffer buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    writer.StartObject();
    writer.Key("e");
    writer.String(type);
    for (const auto& [name, value] : strings) {
        writer.Key(name);
        writer.String(value.c_str(), static_cast<rapidjson::SizeType>(value.size()));
    }
    for (const auto& [name, value] : numbers) {
        writer.Key(name);
        writer.Int64(value);
    }
    writer.EndObject();
    return buffer.GetString();
}
}

bool Journal::SessionStarted()
{
#ifdef _WIN32
    const auto pid = static_cast<std::int64_t>(GetCurrentProcessId());
#else
    const auto pid = static_cast<std::int64_t>(::getpid());
#endif
    return Append(event("session", { { "at", NowUtc() } }, { { "pid", pid } }));
}

bool Journal::Started(const std::string& source) { return Append(event("start", { { "s", source } })); }

bool Journal::Installed(const std::string& target, const InstalledEntry& entry)
{
    return Append(event("installed", { { "t", target }, { "s", entry.source } },
        { { "size", static_cast<std::int64_t>(entry.size) }, { "mt", entry.modified },
          { "smt", entry.sourceModified } }));
}

bool Journal::Failed(const std::string& source) { return Append(event("failed", { { "s", source } })); }

bool Journal::Scanned(const std::string& source, const std::string& record)
{
    rapidjson::StringBuffer buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    writer.StartObject();
    writer.Key("e"); writer.String("scanned");
    writer.Key("s"); writer.String(source.c_str(), static_cast<rapidjson::SizeType>(source.size()));
    writer.Key("record"); writer.RawValue(record.c_str(), record.size(), rapidjson::kObjectType);
    writer.EndObject();
    return Append(buffer.GetString());
}

bool Journal::SessionEnded(const std::string& status)
{
    return Append(event("end", { { "status", status }, { "at", NowUtc() } }));
}

void Journal::CloseFile()
{
    std::lock_guard lock(_mutex);
    if (_file) {
        std::fclose(_file);
        _file = nullptr;
    }
}

void Journal::Close()
{
    std::lock_guard lock(_mutex);
    if (_file) {
        std::fclose(_file);
        _file = nullptr;
    }
#ifdef _WIN32
    if (_lock) {
        CloseHandle(static_cast<HANDLE>(_lock));
        _lock = nullptr;
    }
#else
    if (_lock >= 0) {
        ::close(_lock);
        _lock = -1;
    }
#endif
}

bool JobRun::Abort()
{
    if (!Active()) return true;
    return Finished("failed");
}

JobRun::~JobRun()
{
    try {
        Abort();
    }
    catch (...) {
    }
}

namespace {
std::size_t testHook(const char* name);
}

bool JobRun::Begin(const JobBinding& binding, const std::string& operation, const fs::path& input,
    const fs::path& output, std::size_t total, std::size_t completed, std::string& error)
{
    if (binding.id.empty()) return true;
    if (!validId(binding.id)) {
        error = "invalid job id";
        return false;
    }
    const auto directory = JournalDirectory(operation, output, binding.id);
    const bool usesMarker = !usesScanCheckpoint(operation);
    std::error_code ec;
    ScopedJobLock reservationUpdate;
    if (operation == "catalog") {
        if (!lockCatalogReservations(reservationUpdate, error) ||
            !checkCatalogReservations({{binding.catalogReservation, input}}, binding.id, false, error)) {
            return false;
        }
    }
    if (usesMarker && binding.resume) {
        // Never adopt (or write into) a marker left by a different run.
        const auto owner = markerJobId(directory);
        if (owner != binding.id) {
            error = owner.empty()
                ? "the output's in-progress marker '" + utf8(directory) + "' has no job identity"
                : "the output's in-progress marker belongs to job " + owner;
            return false;
        }
    }
    if (!usesMarker) {
        fs::create_directories(directory, ec);
        if (ec) {
            error = "cannot create job state directory '" + utf8(directory) + "': " + ec.message();
            return false;
        }
    }
    if (!_journal.Open(binding.id, directory, error)) return false;
    std::lock_guard lock(_mutex);
    if (binding.resume) {
        const auto existing = LoadRecord(binding.id);
        if (!existing) {
            error = "the job record was removed before resume acquired ownership";
            _journal.Close();
            return false;
        }
        if (!existing->catalogReservation.empty() && existing->catalogReservation != binding.catalogReservation) {
            error = "the recorded catalog reservation does not match the current database and library identity";
            _journal.Close();
            return false;
        }
        _record = *existing;
    }
    _record.id = binding.id;
    _record.operation = operation;
    _record.input = utf8(input);
    _record.output = utf8(output);
    if (!binding.invocation.empty()) _record.invocation = binding.invocation;
    if (!binding.fingerprint.empty()) _record.fingerprint = binding.fingerprint;
    _record.catalogReservation = binding.catalogReservation;
    if (!binding.retryItems.empty()) _record.retryItems = binding.retryItems;
    if (_record.created.empty()) _record.created = NowUtc();
    _record.state = "running";
    _record.pauseReason.clear();
#ifdef _WIN32
    _record.pid = GetCurrentProcessId();
#else
    _record.pid = static_cast<std::uint64_t>(::getpid());
#endif
    ++_record.sessions;
    _record.total = total;
    _record.completed = completed;
    _record.failed = 0;
    if (usesMarker && !binding.resume) {
        // Written before the registry record, so every registered job's marker carries its identity.
        rapidjson::StringBuffer buffer;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
        writer.StartObject();
        writer.Key("schemaVersion"); writer.Uint(1);
        writer.Key("jobId"); writer.String(_record.id.c_str());
        writer.Key("operation"); writer.String(_record.operation.c_str());
        writer.Key("input"); writer.String(_record.input.c_str());
        writer.Key("created"); writer.String(_record.created.c_str());
        writer.EndObject();
        if (!writeFileAtomic(directory / runIdentityName, buffer.GetString())) {
            error = "cannot write the job identity into '" + utf8(directory) + "'";
            _journal.Close();
            RemoveMarkerJobFiles(directory);
            return false;
        }
    }
    if (!SaveLocked() || !_journal.SessionStarted()) {
        error = "cannot persist job " + binding.id + "; no media work was started";
        _journal.Close();
        return false;
    }
    _active = true;
    if (testHook("AUDIOLIBRARYTOOLKIT_TEST_PAUSE_ON_BEGIN")) PauseController::Request(PauseScope::Album, "user");
    {
        std::lock_guard handlerLock(g_jobStartedMutex);
        if (g_jobStarted) g_jobStarted(_record, binding.resume);
    }
    spdlog::info("Job {}: if this run is paused or interrupted, continue with: AudioLibraryToolkit resume {}",
        _record.id, _record.id);
    return true;
}

bool JobRun::SaveLocked()
{
    _record.updated = NowUtc();
    if (!SaveRecord(_record)) {
        spdlog::error("Cannot persist job {} registry; stopping at the next safe point. "
            "Check the job state directory.", _record.id);
        PauseController::Request(PauseScope::Immediate, "job-state-write-failed");
        return false;
    }
    _lastSave = steadySeconds();
    return true;
}

bool JobRun::SetTotal(std::size_t total, std::optional<std::size_t> completed)
{
    if (!Active()) return true;
    std::lock_guard lock(_mutex);
    if (_record.total != total || (completed && _record.completed != *completed)) {
        _record.total = total;
        if (completed) _record.completed = *completed;
        if (!SaveLocked()) return false;
    }
    if (testHook("AUDIOLIBRARYTOOLKIT_TEST_PAUSE_AFTER_DISCOVERY")) {
        PauseController::Request(PauseScope::Album, "user");
    }
    return true;
}

namespace {
// Test-only hooks: pause or terminate abruptly after N items of a session, for deterministic regression tests.
std::size_t testHook(const char* name)
{
#ifdef _WIN32
    char buffer[32]{};
    const DWORD copied = GetEnvironmentVariableA(name, buffer, sizeof(buffer));
    if (copied == 0 || copied >= sizeof(buffer)) return 0;
    const char* value = buffer;
#else
    const char* value = std::getenv(name);
    if (!value || !*value) return 0;
#endif
    return static_cast<std::size_t>(std::strtoull(value, nullptr, 10));
}
}

void JobRun::Progress(const std::string& lastItem, bool failed)
{
    if (!Active()) return;
    std::lock_guard lock(_mutex);
    _record.lastItem = lastItem;
    ++_record.completed;
    ++_sessionItems;
    if (failed) {
        ++_record.failed;
        if (std::ranges::find(_record.failedItems, lastItem) == _record.failedItems.end()) {
            _record.failedItems.push_back(lastItem);
        }
    }
    else {
        std::erase(_record.failedItems, lastItem);
    }
    if (steadySeconds() - _lastSave >= 5) SaveLocked();
    static const auto pauseAfter = testHook("AUDIOLIBRARYTOOLKIT_TEST_PAUSE_AFTER_ITEMS");
    static const auto exitAfter = testHook("AUDIOLIBRARYTOOLKIT_TEST_EXIT_AFTER_ITEMS");
    if (pauseAfter && _sessionItems == pauseAfter) PauseController::Request(PauseScope::Item, "user");
    if (exitAfter && _sessionItems == exitAfter) std::_Exit(70);
}

bool JobRun::Paused(const std::string& reason)
{
    if (!Active()) return true;
    std::lock_guard lock(_mutex);
    if (!_journal.SessionEnded("paused")) return false;
    _record.state = "paused";
    _record.pauseReason = reason.empty() ? "user" : reason;
    if (!SaveLocked()) return false;
    _journal.Close();
    _active = false;
    return true;
}

bool JobRun::Finished(const std::string& status)
{
    if (!Active()) return true;
    std::lock_guard lock(_mutex);
    if (!_journal.SessionEnded(status)) return false;
    if (status == "failed-items" || status == "failed") {
        _record.state = status;
        if (!SaveLocked()) return false;
        _journal.Close();
        _active = false;
        if (status == "failed-items" && !usesScanCheckpoint(_record.operation)) {
            RemoveMarkerJobFiles(CommonUtils::path_from_utf8(_record.output) / MarkerName(_record.operation));
        }
        return true;
    }
    if (status != "completed" && status != "abandoned") {
        _record.state = status;
        if (!SaveLocked()) return false;
        _journal.Close();
        _active = false;
        return true;
    }

    _journal.CloseFile();
    std::string error;
    if (!removeRecordContents(_record.id, usesScanCheckpoint(_record.operation), error)) {
        spdlog::error("Cannot remove terminal job state '{}': {}", _record.id, error);
        _record.state = "failed";
        SaveLocked();
        _journal.Close();
        _active = false;
        return false;
    }

    std::error_code ec;
    if (status == "completed") {
        // A completed run supersedes earlier failed-item records for the same output.
        const auto output = fs::weakly_canonical(CommonUtils::path_from_utf8(_record.output), ec);
        for (const auto& other : ListRecords()) {
            if (other.operation != _record.operation || other.status != "failed-items") continue;
            const auto recorded = fs::weakly_canonical(CommonUtils::path_from_utf8(other.output), ec);
            if (!ec && recorded == output && !removeRecordContents(other.id, usesScanCheckpoint(other.operation), error)) {
                spdlog::warn("Cannot remove superseded failed job state '{}': {}", other.id, error);
            }
        }
        // A completed catalog publication supersedes earlier failed runs for the same catalog and library,
        // for example a run refused by the mass-removal safeguard and then rerun with authorization.
        if (_record.operation == "catalog" && !_record.catalogReservation.empty()) {
            for (const auto& other : ListRecords()) {
                if (other.id == _record.id || other.operation != "catalog" ||
                    other.catalogReservation != _record.catalogReservation ||
                    (other.status != "failed" && other.status != "failed-items")) continue;
                if (!RemoveRecord(other.id, error)) {
                    spdlog::warn("Cannot remove superseded failed catalog job '{}': {}", other.id, error);
                }
                else {
                    spdlog::info("Removed superseded failed catalog job '{}'.", other.id);
                }
            }
        }
    }
    _journal.Close();
    if (usesScanCheckpoint(_record.operation)) {
        fs::remove_all(native(jobDirectory(_record.id)), ec);
        if (ec) spdlog::warn("Cannot remove completed scan state '{}': {}", _record.id, ec.message());
    }
    else {
        const auto marker = CommonUtils::path_from_utf8(_record.output) / MarkerName(_record.operation);
        RemoveMarkerJobFiles(marker);
        if (status == "abandoned") {
            fs::remove(native(marker), ec);
            if (ec) spdlog::warn("Cannot remove unused job marker '{}': {}", utf8(marker), ec.message());
        }
    }
    _active = false;
    return true;
}

}
