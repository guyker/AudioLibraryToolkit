#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <spdlog/common.h>

namespace RunLogging
{
    struct Diagnostic
    {
        std::string code, message, path;
        std::vector<std::string> actions;
        bool chooseOutput = false;
    };

    struct ProgressItem
    {
        std::string path, stage;
        std::optional<std::size_t> index, total;
        std::optional<double> fraction;
    };

    struct ProgressSnapshot
    {
        std::string phase, label, unit, detail, state = "running";
        std::uint64_t phaseId{}, sequence{}, elapsedMs{}, phaseElapsedMs{};
        std::size_t completed{};
        std::optional<std::size_t> total;
        std::optional<std::uint64_t> etaMs;
        // Layout-based stage estimate in [0,1] for stages whose total is unknown.
        std::optional<double> estimatedFraction;
        double overallFraction{};
        std::optional<ProgressItem> item;
    };

    struct CatalogRescanSummary
    {
        std::string libraryId, mode; // mode: "quick" or "deep"
        std::uint64_t reusedTracks{}, readTracks{}, removedFiles{};
    };

    bool Start(const std::string& operation,
        const std::optional<std::filesystem::path>& logDirectory = std::nullopt,
        bool deferConsoleUntilConfigured = false);
    void SetConsoleToStderr(bool enabled);
    void SetDiagnosticHandler(std::function<void(Diagnostic)> handler);
    void EmitDiagnostic(Diagnostic diagnostic);
    void ReportDiagnostic(const Diagnostic& diagnostic);
    // Worker hook for the per-library counts of a committed catalog publication.
    void SetCatalogSummaryHandler(std::function<void(CatalogRescanSummary)> handler);
    void EmitCatalogSummary(CatalogRescanSummary summary);
    void SetProgressEventHandler(std::function<void(std::string, ProgressSnapshot)> handler);
    // resumedFraction: share of a resumed job's items finished by earlier sessions; the overall
    // progress starts from it so a resume continues the original task instead of restarting at 0%.
    void ConfigureOperationProgress(const std::string& operation, bool preview = false, std::size_t quarantineAlbums = 0,
        double resumedFraction = 0);
    void SetFileLevel(spdlog::level::level_enum level);
    // File-only diagnostics; returns false when logging at the requested level is unavailable or disabled.
    bool RecordError(const std::string& message);
    bool RecordWarning(const std::string& message);
    // Transient console-only progress; ordinary log messages end the active line first.
    void ShowProgress(const std::string& message);
    void ClearProgress();
    std::optional<std::filesystem::path> CurrentLogPath();
    void Finish(int exitCode);

    // Phase progress: redraws one interactive line every second or when detail changes,
    // logs a snapshot every five seconds when redirected, and logs a final line. Counters are thread-safe.
    // Message: "<label>: <count>[/<total>] <unit> (<percent>% | ~<percent>% estimated | total unknown)[, <n> <secondaryUnit>][ | detail], <elapsed>[, [~]ETA]".
    class PhaseProgress
    {
    public:
        PhaseProgress(std::string label, std::optional<std::size_t> total = std::nullopt,
            std::string unit = "files", std::string secondaryUnit = {}, std::string phase = {});
        ~PhaseProgress();
        PhaseProgress(const PhaseProgress&) = delete;
        PhaseProgress& operator=(const PhaseProgress&) = delete;

        void Advance(std::size_t count = 1) { _completed.fetch_add(count, std::memory_order_relaxed); }
        void AdvanceSecondary(std::size_t count = 1) { _secondary.fetch_add(count, std::memory_order_relaxed); }
        // Items finished by earlier sessions of a resumed job: counted as completed, excluded from the ETA rate.
        void AddResumed(std::size_t count)
        {
            _resumed.fetch_add(count, std::memory_order_relaxed);
            _completed.fetch_add(count, std::memory_order_relaxed);
        }
        // Only used while the total is unknown; values are clamped to [0,1] and never decrease.
        void SetEstimatedFraction(double fraction);
        void SetDetail(std::string detail);
        void SetItem(ProgressItem item);
        // For parallel workers: an item reporting a fraction stays displayed while its updates
        // remain fresh; other shared items replace it only after it goes quiet.
        void SetSharedItem(ProgressItem item);
        void Finish(bool success = true);

    private:
        std::string Message() const;
        void Emit(std::string state = "running") const;
        void Stop();

        std::string _label;
        std::string _phase;
        std::uint64_t _phaseId{};
        std::optional<std::size_t> _total;
        std::string _unit;
        std::string _secondaryUnit;
        std::atomic_size_t _completed{ 0 };
        std::atomic_size_t _secondary{ 0 };
        std::atomic_size_t _resumed{ 0 };
        std::atomic<double> _estimate{ -1.0 };
        std::chrono::steady_clock::time_point _started{ std::chrono::steady_clock::now() };
        bool _finished = false;
        std::mutex _mutex;
        bool _detailChanged = false;
        std::condition_variable_any _wake;
        mutable std::mutex _detailMutex;
        std::string _detail;
        std::optional<ProgressItem> _item;
        std::chrono::steady_clock::time_point _measuredAt{};
        std::jthread _worker;
    };
}
