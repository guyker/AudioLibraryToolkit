#include "RunLogging.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <memory>
#include <map>
#include <set>
#include <iostream>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

#ifdef _WIN32
#include <process.h>
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <unistd.h>
#endif

#include <spdlog/logger.h>
#include <spdlog/details/log_msg_buffer.h>
#include <spdlog/sinks/basic_file_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/spdlog.h>

#include "CommonUtils.h"
#include "PlatformUtils.h"

namespace
{
namespace fs = std::filesystem;
constexpr auto kRetention = std::chrono::hours(24 * 30);
constexpr std::uintmax_t kMaximumLogBytes = 1024ull * 1024 * 1024;
std::atomic<std::uint64_t> runSequence{ 0 };
std::shared_ptr<spdlog::sinks::sink> fileSink;
std::optional<fs::path> runLogPath;
fs::path activeMarkerPath;
std::chrono::steady_clock::time_point runStartedAt;
std::mutex diagnosticHandlerMutex;
std::function<void(RunLogging::Diagnostic)> diagnosticHandler;
std::function<void(RunLogging::CatalogRescanSummary)> catalogSummaryHandler;
thread_local const RunLogging::Diagnostic* currentDiagnostic = nullptr;

void reportLogDiagnostic(const spdlog::details::log_msg& message)
{
    if (message.level < spdlog::level::err) return;
    RunLogging::EmitDiagnostic(currentDiagnostic ? *currentDiagnostic : RunLogging::Diagnostic{
        "operation-error", std::string(message.payload.data(), message.payload.size()), {}, {}, false });
}

bool recordFileDiagnostic(spdlog::level::level_enum level, const std::string& message)
{
    if (!fileSink || !fileSink->should_log(level)) return false;
    spdlog::logger logger("afc-file", fileSink);
    logger.log(level, "{}", message);
    logger.flush();
    return true;
}

class ProgressConsoleSink final : public spdlog::sinks::sink
{
public:
    ProgressConsoleSink(bool toStderr, bool defer)
    {
        SetOutput(toStderr);
        _defer = defer;
    }

    void SetOutput(bool toStderr)
    {
        std::lock_guard lock(_mutex);
        auto* output = toStderr ? &std::cerr : &std::cout;
        if (_output == output) {
            FlushPending();
            return;
        }
        ClearLine();
        _output = output;
        _sink = toStderr
            ? std::static_pointer_cast<spdlog::sinks::sink>(
                std::make_shared<spdlog::sinks::stderr_color_sink_mt>())
            : std::static_pointer_cast<spdlog::sinks::sink>(
                std::make_shared<spdlog::sinks::stdout_color_sink_mt>());
        _sink->set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%t] [%^%l%$] %v");
        FlushPending();
    }

    void log(const spdlog::details::log_msg& message) override
    {
        reportLogDiagnostic(message);
        std::lock_guard lock(_mutex);
        if (_defer && _pending.size() < 64) {
            _pending.emplace_back(message);
            return;
        }
        if (_defer) FlushPending();
        ClearLine();
        _sink->log(message);
    }
    void flush() override
    {
        std::lock_guard lock(_mutex);
        _sink->flush();
    }
    void set_pattern(const std::string& pattern) override
    {
        std::lock_guard lock(_mutex);
        _sink->set_pattern(pattern);
    }
    void set_formatter(std::unique_ptr<spdlog::formatter> formatter) override
    {
        std::lock_guard lock(_mutex);
        _sink->set_formatter(std::move(formatter));
    }
    void Show(const std::string& message)
    {
        std::lock_guard lock(_mutex);
        if (!PlatformUtils::IsStdoutInteractive()) return;
        auto display = message;
        for (auto& character : display) {
            if (static_cast<unsigned char>(character) < 32 || character == '\x7f') character = '?';
        }
        const auto limit = PlatformUtils::ConsoleWidth() - 1;
        if (display.size() > limit) {
            // A byte budget conservatively bounds UTF-8 columns; never split a code point.
            auto end = limit;
            while (end > 0 && (static_cast<unsigned char>(display[end]) & 0xc0) == 0x80) --end;
            display.resize(end);
        }
        const auto previousLength = (std::min)(_lineLength, limit);
        const auto padding = previousLength > display.size() ? previousLength - display.size() : 0;
        *_output << '\r' << display << std::string(padding, ' ') << std::flush;
        _lineLength = display.size();
    }
    void Clear()
    {
        std::lock_guard lock(_mutex);
        ClearLine();
    }

private:
    void FlushPending()
    {
        for (const auto& entry : _pending) _sink->log(entry);
        _pending.clear();
        _defer = false;
    }
    void ClearLine()
    {
        if (_lineLength == 0) return;
        *_output << '\r' << std::string((std::min)(_lineLength, PlatformUtils::ConsoleWidth() - 1), ' ')
            << '\r' << std::flush;
        _lineLength = 0;
    }
    std::shared_ptr<spdlog::sinks::sink> _sink;
    std::ostream* _output{};
    std::mutex _mutex;
    std::size_t _lineLength{ 0 };
    bool _defer{};
    std::vector<spdlog::details::log_msg_buffer> _pending;
};

std::shared_ptr<ProgressConsoleSink> consoleSink;
bool consoleToStderr{ false };
std::mutex progressHandlerMutex;
std::function<void(std::string, RunLogging::ProgressSnapshot)> progressEventHandler;
std::map<std::string, double> progressWeights, progressFractions;
std::chrono::steady_clock::time_point operationProgressStarted;
std::uint64_t phaseSequence{}, eventSequence{};
double overallProgress{};
std::set<std::uint64_t> activePhases;
std::size_t expectedQuarantineAlbums{}, finishedQuarantineAlbums{};

unsigned long currentProcessId()
{
#ifdef _WIN32
    return GetCurrentProcessId();
#else
    return static_cast<unsigned long>(getpid());
#endif
}

bool processIsAlive(unsigned long processId)
{
#ifdef _WIN32
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);
    if (process == nullptr) return GetLastError() != ERROR_INVALID_PARAMETER;
    DWORD exitCode = 0;
    const bool alive = !GetExitCodeProcess(process, &exitCode) || exitCode == STILL_ACTIVE;
    CloseHandle(process);
    return alive;
#else
    if (processId == 0) return false;
    if (kill(static_cast<pid_t>(processId), 0) == 0) return true;
    return errno == EPERM;
#endif
}

fs::path defaultLogDirectory()
{
#ifdef _WIN32
    const DWORD localAppDataLength = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
    if (localAppDataLength > 1) {
        std::vector<wchar_t> localAppData(localAppDataLength);
        const DWORD copied = GetEnvironmentVariableW(
            L"LOCALAPPDATA", localAppData.data(), localAppDataLength);
        if (copied > 0 && copied < localAppDataLength) {
            return fs::path(localAppData.data()) / L"AudioLibraryToolkit" / L"logs";
        }
    }
#else
    const char* stateHome = std::getenv("XDG_STATE_HOME");
    if (stateHome != nullptr && *stateHome != '\0') {
        return fs::path(stateHome) / "AudioLibraryToolkit" / "logs";
    }
    const char* home = std::getenv("HOME");
    if (home != nullptr && *home != '\0') {
        return fs::path(home) / ".local" / "state" / "AudioLibraryToolkit" / "logs";
    }
#endif
    std::error_code ec;
    auto temporary = fs::temp_directory_path(ec);
    if (ec) throw fs::filesystem_error("Cannot locate a log directory", ec);
    return temporary / "AudioLibraryToolkit" / "logs";
}

std::string runId()
{
    const auto now = std::chrono::system_clock::now();
    const auto milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(
        now.time_since_epoch()).count() % 1000;
    const auto time = std::chrono::system_clock::to_time_t(now);
    std::tm localTime{};
#ifdef _WIN32
    localtime_s(&localTime, &time);
#else
    localtime_r(&time, &localTime);
#endif
    std::ostringstream result;
    result << std::put_time(&localTime, "%Y%m%d_%H%M%S") << '_'
        << std::setw(3) << std::setfill('0') << milliseconds << '_'
        << currentProcessId() << '_'
        << runSequence.fetch_add(1, std::memory_order_relaxed);
    return result.str();
}

spdlog::filename_t toFilename(const fs::path& path)
{
#ifdef _WIN32
    return path.wstring();
#else
    return CommonUtils::path_to_utf8(path);
#endif
}

std::shared_ptr<spdlog::sinks::sink> createConsoleSink(bool defer = false)
{
    consoleSink = std::make_shared<ProgressConsoleSink>(consoleToStderr, defer);
    consoleSink->set_level(spdlog::level::info);
    return consoleSink;
}

bool isActiveLog(const fs::path& path)
{
    auto marker = path;
    marker += ".active";
    std::error_code ec;
    if (!fs::exists(marker, ec)) return static_cast<bool>(ec);

    std::ifstream input(marker);
    unsigned long processId = 0;
    input >> processId;
    if (!input || processId == 0 || processIsAlive(processId)) return true;

    fs::remove(marker, ec);
    return false;
}

void pruneLogs(const fs::path& directory, const fs::path& currentLog)
{
    struct LogFile
    {
        fs::path path;
        fs::file_time_type modified;
        std::uintmax_t size;
    };
    std::vector<LogFile> inactiveLogs;
    std::uintmax_t totalBytes = 0;
    std::error_code ec;
    const auto now = fs::file_time_type::clock::now();
    for (fs::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
        const auto status = it->symlink_status(ec);
        const auto filename = CommonUtils::path_to_utf8(it->path().filename());
        if (ec || !fs::is_regular_file(status) || it->path().extension() != ".log" ||
            !filename.starts_with("afc-")) {
            ec.clear();
            continue;
        }
        const auto size = it->file_size(ec);
        if (ec) {
            ec.clear();
            continue;
        }
        totalBytes += size;
        if (it->path() == currentLog || isActiveLog(it->path())) continue;

        const auto modified = it->last_write_time(ec);
        if (ec) {
            ec.clear();
            continue;
        }
        if (now - modified > kRetention) {
            if (fs::remove(it->path(), ec) && !ec) totalBytes -= size;
            if (ec) spdlog::warn("Could not remove expired session log '{}': {}",
                CommonUtils::path_to_utf8(it->path()), ec.message());
            ec.clear();
            continue;
        }
        inactiveLogs.push_back({ it->path(), modified, size });
    }
    if (ec) {
        spdlog::warn("Could not inspect all session logs for retention cleanup: {}", ec.message());
        return;
    }
    std::ranges::sort(inactiveLogs, {}, &LogFile::modified);
    for (const auto& log : inactiveLogs) {
        if (totalBytes <= kMaximumLogBytes) break;
        if (fs::remove(log.path, ec) && !ec) totalBytes -= log.size;
        if (ec) spdlog::warn("Could not remove session log '{}': {}",
            CommonUtils::path_to_utf8(log.path), ec.message());
        ec.clear();
    }
    if (totalBytes > kMaximumLogBytes) {
        spdlog::warn("Session logs exceed the 1 GiB retention limit; active or inaccessible logs were retained.");
    }
}
}

void emitProgressEvent(std::string message, RunLogging::ProgressSnapshot snapshot)
{
    std::function<void(std::string, RunLogging::ProgressSnapshot)> handler;
    {
        std::lock_guard lock(progressHandlerMutex);
        handler = progressEventHandler;
        if (!handler) return;
        snapshot.elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - operationProgressStarted).count();
        double fraction = snapshot.total && *snapshot.total > 0
            ? static_cast<double>(snapshot.completed) / *snapshot.total
            : snapshot.estimatedFraction.value_or(0);
        if (snapshot.phase == "conversion.execution" && snapshot.total && *snapshot.total > 0 &&
            snapshot.item && snapshot.item->fraction) {
            fraction = (snapshot.completed + .8 * *snapshot.item->fraction) / *snapshot.total;
        }
        if (snapshot.state == "finished") fraction = 1;
        if (snapshot.phase == "quarantine.copy" && expectedQuarantineAlbums) {
            fraction = (finishedQuarantineAlbums + fraction) / expectedQuarantineAlbums;
            if (snapshot.state == "finished") ++finishedQuarantineAlbums;
        }
        // Repeated batch phases contribute their cumulative counters, never a new budget.
        auto& reached = progressFractions[snapshot.phase];
        reached = (std::max)(reached, std::clamp(fraction, 0.0, 1.0));
        double weighted = 0;
        for (const auto& [phase, weight] : progressWeights) weighted += weight * progressFractions[phase];
        overallProgress = (std::max)(overallProgress, (std::min)(weighted, 0.99));
        snapshot.overallFraction = overallProgress;
        if (snapshot.state == "running") activePhases.insert(snapshot.phaseId);
        const bool visible = activePhases.empty() || snapshot.phaseId == *activePhases.rbegin();
        if (snapshot.state != "running") activePhases.erase(snapshot.phaseId);
        if (!visible) return;
        snapshot.sequence = ++eventSequence;
        handler(std::move(message), std::move(snapshot));
    }
}

void RunLogging::SetConsoleToStderr(bool enabled)
{
    consoleToStderr = enabled;
    if (consoleSink) consoleSink->SetOutput(enabled);
}

void RunLogging::SetProgressEventHandler(std::function<void(std::string, ProgressSnapshot)> handler)
{
    std::lock_guard lock(progressHandlerMutex);
    progressEventHandler = std::move(handler);
}

void RunLogging::ConfigureOperationProgress(const std::string& operation, bool preview, std::size_t quarantineAlbums,
    double resumedFraction)
{
    std::lock_guard lock(progressHandlerMutex);
    progressWeights.clear();
    progressFractions.clear();
    activePhases.clear();
    expectedQuarantineAlbums = quarantineAlbums;
    finishedQuarantineAlbums = 0;
    overallProgress = 0;
    phaseSequence = eventSequence = 0;
    operationProgressStarted = std::chrono::steady_clock::now();
    if (operation == "convert") {
        progressWeights = preview
            ? std::map<std::string, double>{{"conversion.discovery", .2}, {"conversion.planning", .79}}
            : std::map<std::string, double>{{"conversion.discovery", .05}, {"conversion.planning", .05},
                {"conversion.execution", .85}, {"conversion.finalization", .04}};
    } else if (operation == "catalog") {
        progressWeights = {{"scan.discovery", .05}, {"scan.collection", .05},
            {"scan.metadata", .7}, {"database.records", .14}, {"scan.publication", .05}};
    } else if (operation == "duplicates") {
        const double scale = quarantineAlbums ? .4 : 1;
        progressWeights = {{"catalog.loading", .1 * scale}, {"catalog.validation", .1 * scale},
            {"duplicates.indexing", .1 * scale}, {"duplicates.candidates", .1 * scale},
            {"duplicates.matching", .25 * scale}, {"duplicates.comparison", .25 * scale},
            {"duplicates.report", .09 * scale}};
        if (quarantineAlbums) progressWeights["quarantine.copy"] = .594;
    } else if (operation == "listCatalogs") {
        progressWeights = {{"catalog.inventory", .99}};
    } else if (operation == "repair") {
        progressWeights = preview
            ? std::map<std::string, double>{{"repair.discovery", .1}, {"repair.inspection", .7},
                {"repair.planning", .19}}
            : std::map<std::string, double>{{"repair.discovery", .05}, {"repair.inspection", .35},
                {"repair.planning", .1}, {"repair.installation", .45}, {"repair.finalization", .04}};
    }
    // Discovery and planning repeat on resume, so the floor covers only the per-item work phase. Once that
    // phase counts the earlier items again its weighted value exceeds the floor and progress keeps rising.
    static const std::map<std::string, std::string> itemPhases{
        {"convert", "conversion.execution"}, {"catalog", "scan.metadata"}, {"repair", "repair.installation"}};
    if (const auto phase = itemPhases.find(operation); !preview && phase != itemPhases.end() &&
        std::isfinite(resumedFraction) && resumedFraction > 0) {
        overallProgress = (std::min)(std::clamp(resumedFraction, 0.0, 1.0) * progressWeights[phase->second], 0.99);
    }
}

bool RunLogging::Start(const std::string& operation,
    const std::optional<std::filesystem::path>& logDirectory, bool deferConsoleUntilConfigured)
{
    runStartedAt = std::chrono::steady_clock::now();
    std::vector<spdlog::sink_ptr> sinks{ createConsoleSink(deferConsoleUntilConfigured) };
    fileSink.reset();
    runLogPath.reset();
    activeMarkerPath.clear();

    try {
        const auto directory = logDirectory ? *logDirectory : defaultLogDirectory();
        std::error_code ec;
        fs::create_directories(directory, ec);
        if (ec) {
            throw fs::filesystem_error("Cannot create the session log directory", directory, ec);
        }
        if (!fs::is_directory(directory, ec)) {
            if (ec) throw fs::filesystem_error("Cannot inspect the session log directory", directory, ec);
            throw fs::filesystem_error("Session log path is not a directory", directory,
                std::make_error_code(std::errc::not_a_directory));
        }

        runLogPath = directory / ("afc-" + runId() + ".log");
        activeMarkerPath = *runLogPath;
        activeMarkerPath += ".active";
        {
            std::ofstream marker(activeMarkerPath, std::ios::out | std::ios::trunc);
            if (!marker) throw std::runtime_error("Cannot reserve the active session log marker.");
            marker << currentProcessId() << '\n';
            marker.flush();
            if (!marker) throw std::runtime_error("Cannot write the active session log marker.");
        }

        auto file = std::make_shared<spdlog::sinks::basic_file_sink_mt>(toFilename(*runLogPath), false);
        file->set_level(spdlog::level::debug);
        file->set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%t] [%l] %v");
        fileSink = file;
        sinks.push_back(file);
    }
    catch (const std::exception& error) {
        if (!activeMarkerPath.empty()) {
            std::error_code ec;
            fs::remove(activeMarkerPath, ec);
        }
        runLogPath.reset();
        activeMarkerPath.clear();
        auto logger = std::make_shared<spdlog::logger>("afc", sinks.begin(), sinks.end());
        logger->set_level(spdlog::level::trace);
        spdlog::set_default_logger(std::move(logger));
        spdlog::error("Session log could not be created; continuing with console logging only: {}",
            error.what());
        return false;
    }

    auto logger = std::make_shared<spdlog::logger>("afc", sinks.begin(), sinks.end());
    logger->set_level(spdlog::level::trace);
    logger->flush_on(spdlog::level::warn);
    spdlog::set_default_logger(std::move(logger));
    spdlog::info("Request started: {} (run {})", operation, runLogPath->stem().string());
    spdlog::info("Session log: {}", CommonUtils::path_to_utf8(*runLogPath));
    pruneLogs(runLogPath->parent_path(), *runLogPath);
    return true;
}

void RunLogging::SetFileLevel(spdlog::level::level_enum level)
{
    if (fileSink) fileSink->set_level(level);
}

bool RunLogging::RecordError(const std::string& message)
{
    return recordFileDiagnostic(spdlog::level::err, message);
}

void RunLogging::SetDiagnosticHandler(std::function<void(Diagnostic)> handler)
{
    std::lock_guard lock(diagnosticHandlerMutex);
    diagnosticHandler = std::move(handler);
}

void RunLogging::EmitDiagnostic(Diagnostic diagnostic)
{
    std::function<void(Diagnostic)> handler;
    {
        std::lock_guard lock(diagnosticHandlerMutex);
        handler = diagnosticHandler;
    }
    if (handler) handler(std::move(diagnostic));
}

void RunLogging::SetCatalogSummaryHandler(std::function<void(CatalogRescanSummary)> handler)
{
    std::lock_guard lock(diagnosticHandlerMutex);
    catalogSummaryHandler = std::move(handler);
}

void RunLogging::EmitCatalogSummary(CatalogRescanSummary summary)
{
    std::function<void(CatalogRescanSummary)> handler;
    {
        std::lock_guard lock(diagnosticHandlerMutex);
        handler = catalogSummaryHandler;
    }
    if (handler) handler(std::move(summary));
}

void RunLogging::ReportDiagnostic(const Diagnostic& diagnostic)
{
    struct RestoreDiagnostic
    {
        const Diagnostic* previous;
        ~RestoreDiagnostic() { currentDiagnostic = previous; }
    } restore{ currentDiagnostic };
    currentDiagnostic = &diagnostic;
    std::string text = diagnostic.message;
    if (!diagnostic.path.empty()) text += "\nAffected path: " + diagnostic.path;
    for (const auto& action : diagnostic.actions) text += "\nNext step: " + action;
    spdlog::error("{}", text);
}

bool RunLogging::RecordWarning(const std::string& message)
{
    return recordFileDiagnostic(spdlog::level::warn, message);
}

void RunLogging::ShowProgress(const std::string& message)
{
    if (consoleSink) consoleSink->Show(message);
}

void RunLogging::ClearProgress()
{
    if (consoleSink) consoleSink->Clear();
}

namespace
{
constexpr auto sharedItemFreshness = std::chrono::milliseconds(1500);

std::string formatElapsed(long long seconds)
{
    if (seconds < 60) return std::to_string(seconds) + "s";
    if (seconds < 3600) return std::to_string(seconds / 60) + "m " + std::to_string(seconds % 60) + "s";
    return std::to_string(seconds / 3600) + "h " + std::to_string(seconds % 3600 / 60) + "m";
}
}

RunLogging::PhaseProgress::PhaseProgress(std::string label, std::optional<std::size_t> total,
    std::string unit, std::string secondaryUnit, std::string phase)
    : _label(std::move(label)), _phase(phase.empty() ? _label : std::move(phase)),
      _total(total), _unit(std::move(unit)), _secondaryUnit(std::move(secondaryUnit))
{
    {
        std::lock_guard lock(progressHandlerMutex);
        _phaseId = ++phaseSequence;
    }
    spdlog::info("{}", Message());
    Emit();
    const bool interactive = PlatformUtils::IsStdoutInteractive();
    _worker = std::jthread([this, interactive](std::stop_token stop) {
        std::unique_lock lock(_mutex);
        unsigned ticks = 0;
        while (!stop.stop_requested()) {
            _wake.wait_for(lock, stop, std::chrono::seconds(1),
                [this, interactive] { return interactive && _detailChanged; });
            if (stop.stop_requested()) break;
            _detailChanged = false;
            Emit();
            if (interactive) {
                ShowProgress(Message());
            }
            else if (++ticks % 5 == 0) {
                spdlog::info("{}", Message());
            }
        }
    });
}

RunLogging::PhaseProgress::~PhaseProgress()
{
    Finish(false);
}

void RunLogging::PhaseProgress::SetDetail(std::string detail)
{
    {
        std::lock_guard lock(_detailMutex);
        if (_detail == detail) return;
        _detail = std::move(detail);
        _item.reset();
        _measuredAt = {};
    }

    {
        std::lock_guard lock(_mutex);
        _detailChanged = true;
    }
    _wake.notify_all();
}

void RunLogging::PhaseProgress::SetEstimatedFraction(double fraction)
{
    if (_total || !std::isfinite(fraction)) return;
    fraction = std::clamp(fraction, 0.0, 1.0);
    auto current = _estimate.load(std::memory_order_relaxed);
    while (fraction > current &&
        !_estimate.compare_exchange_weak(current, fraction, std::memory_order_relaxed)) {}
}

void RunLogging::PhaseProgress::SetItem(ProgressItem item)
{
    std::lock_guard lock(_detailMutex);
    _item = std::move(item);
    _measuredAt = {};
}

void RunLogging::PhaseProgress::SetSharedItem(ProgressItem item)
{
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard lock(_detailMutex);
    const bool held = _item && _item->path != item.path && _item->fraction &&
        now - _measuredAt < sharedItemFreshness;
    if (held) return;
    _measuredAt = item.fraction ? now : std::chrono::steady_clock::time_point{};
    _item = std::move(item);
}

void RunLogging::PhaseProgress::Emit(std::string state) const
{
    ProgressSnapshot snapshot;
    snapshot.phase = _phase;
    snapshot.label = _label;
    snapshot.phaseId = _phaseId;
    snapshot.unit = _unit;
    snapshot.total = _total;
    snapshot.completed = _completed.load(std::memory_order_relaxed);
    snapshot.state = std::move(state);
    snapshot.phaseElapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - _started).count();
    const auto sessionCompleted = snapshot.completed - (std::min)(snapshot.completed,
        _resumed.load(std::memory_order_relaxed));
    if (_total && sessionCompleted > 0 && snapshot.completed < *_total && snapshot.phaseElapsedMs >= 5000) {
        snapshot.etaMs = static_cast<std::uint64_t>(
            static_cast<long double>(snapshot.phaseElapsedMs) * (*_total - snapshot.completed) / sessionCompleted);
    }
    if (const auto estimate = _estimate.load(std::memory_order_relaxed); !_total && estimate >= 0) {
        snapshot.estimatedFraction = estimate;
        if (estimate > 0 && estimate < 1 && snapshot.phaseElapsedMs >= 5000) {
            snapshot.etaMs = static_cast<std::uint64_t>(
                static_cast<long double>(snapshot.phaseElapsedMs) * (1 - estimate) / estimate);
        }
    }
    {
        std::lock_guard lock(_detailMutex);
        snapshot.detail = _detail;
        snapshot.item = _item;
        if (snapshot.item && snapshot.item->fraction &&
            _measuredAt != std::chrono::steady_clock::time_point{} &&
            std::chrono::steady_clock::now() - _measuredAt >= sharedItemFreshness) {
            snapshot.item->fraction.reset();
        }
    }
    emitProgressEvent(Message(), std::move(snapshot));
}

void RunLogging::PhaseProgress::Finish(bool success)
{
    Stop();
    if (_finished) return;
    _finished = true;
    Emit(success ? "finished" : "stopped");
    spdlog::info("{} [{}].", Message(), success ? "done" : "stopped");
}

void RunLogging::PhaseProgress::Stop()
{
    if (_worker.joinable()) {
        _worker.request_stop();
        _worker.join();
        ClearProgress();
    }
}

std::string RunLogging::PhaseProgress::Message() const
{
    const auto count = _completed.load(std::memory_order_relaxed);
    std::string message = _label + ": " + std::to_string(count);
    if (_total) message += "/" + std::to_string(*_total);
    message += " " + _unit;
    const auto estimate = _estimate.load(std::memory_order_relaxed);
    if (_total) {
        const auto percent = *_total == 0 ? 100 :
            static_cast<unsigned>(static_cast<long double>((std::min)(count, *_total)) * 100 / *_total);
        message += " (" + std::to_string(percent) + "%)";
    }
    else if (estimate >= 0 && !_finished) message += " (~" + std::to_string(static_cast<unsigned>(estimate * 100)) + "% estimated)";
    else message += " (total unknown)";
    if (!_secondaryUnit.empty()) {
        message += ", " + std::to_string(_secondary.load(std::memory_order_relaxed)) + " " + _secondaryUnit;
    }
    {
        std::lock_guard lock(_detailMutex);
        if (!_detail.empty()) message += " | " + _detail;
        if (_item && (_detail.empty() || _detail.find(_item->path) == std::string::npos)) {
            message += " | " + _item->stage + " - " + _item->path;
        }
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::steady_clock::now() - _started).count();
    message += ", " + formatElapsed(elapsed);
    const auto sessionCount = count - (std::min)(count, _resumed.load(std::memory_order_relaxed));
    if (_total && sessionCount > 0 && count < *_total && elapsed >= 5) {
        const auto remaining = static_cast<long long>(
            static_cast<long double>(elapsed) * (*_total - count) / sessionCount);
        message += ", ETA " + formatElapsed(remaining);
    }
    else if (!_total && estimate > 0 && estimate < 1 && elapsed >= 5) {
        message += ", ~ETA " + formatElapsed(static_cast<long long>(elapsed * (1 - estimate) / estimate));
    }
    return message;
}

std::optional<std::filesystem::path> RunLogging::CurrentLogPath()
{
    return runLogPath;
}

void RunLogging::Finish(int exitCode)
{
    // Help, argument errors and failed configuration loads can finish before selecting a stream.
    if (consoleSink) consoleSink->SetOutput(consoleToStderr);
    ClearProgress();
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - runStartedAt).count();
    if (runLogPath) {
        if (fileSink) fileSink->set_level(spdlog::level::info);
        spdlog::info("Request finished: {} (exit code {}, {} ms).",
            exitCode == 0 ? "completed" : "failed", exitCode, elapsed);
        if (auto logger = spdlog::default_logger()) logger->flush();
        auto console = createConsoleSink();
        auto logger = std::make_shared<spdlog::logger>("afc", console);
        logger->set_level(spdlog::level::trace);
        spdlog::set_default_logger(std::move(logger));
        fileSink.reset();
        std::error_code ec;
        fs::remove(activeMarkerPath, ec);
        if (ec) spdlog::warn("Could not release active session log marker '{}': {}",
            CommonUtils::path_to_utf8(activeMarkerPath), ec.message());
    }
}
