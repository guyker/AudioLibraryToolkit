#include "CommandLine.h"
#include "RunLogging.h"
#include "FFmpeg.h"

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <spdlog/spdlog.h>
#include <spdlog/sinks/ostream_sink.h>

#ifdef _WIN32
#include <process.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace
{
void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

std::string readFile(const fs::path& path)
{
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("Could not read session log.");
    return { std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>() };
}

void checkFfmpegDiagnosticRouting()
{
    std::ostringstream output;
    const auto original = spdlog::default_logger();
    struct RestoreLogger
    {
        std::shared_ptr<spdlog::logger> original;
        ~RestoreLogger() { spdlog::set_default_logger(std::move(original)); }
    } restore{ original };
    auto sinks = original->sinks();
    auto capture = std::make_shared<spdlog::sinks::ostream_sink_mt>(output);
    capture->set_pattern("%v");
    sinks.push_back(capture);
    auto logger = std::make_shared<spdlog::logger>("routing-test", sinks.begin(), sinks.end());
    logger->set_level(spdlog::level::trace);
    spdlog::set_default_logger(std::move(logger));
    FFmpeg::initialize_ffmpeg_logging();

    {
        FFmpeg::ScopedLogCapture scoped(fs::path(u8"tool-warning-\u97f3.mp3"), "chapters");
        av_log(nullptr, AV_LOG_WARNING, "scoped FFmpeg warning\n");
        av_log(nullptr, AV_LOG_ERROR, "scoped FFmpeg error\n");
        const auto records = scoped.TakeLogs();
        require(records.size() == 2 && records[0].level == "warning" && records[1].level == "error" &&
            records[0].filePath == CommonUtils::path_to_utf8(fs::path(u8"tool-warning-\u97f3.mp3")) &&
            records[0].stage == "chapters",
            "File-scoped warning/error records lost severity or Unicode context.");
    }
    {
        FFmpeg::ScopedRunLogCapture scoped("scan");
        std::thread worker([] {
            av_log(nullptr, AV_LOG_WARNING, "unscoped FFmpeg warning\n");
            av_log(nullptr, AV_LOG_ERROR, "unscoped FFmpeg error\n");
        });
        worker.join();
        const auto records = scoped.TakeLogs();
        require(records.size() == 2 && records[0].filePath.empty() && records[1].filePath.empty() &&
            records[0].stage == "scan" && records[0].level == "warning" && records[1].level == "error",
            "Worker-thread diagnostics lost severity or invented file context.");
    }
    av_log(nullptr, AV_LOG_WARNING, "uncaptured FFmpeg warning\n");
    av_log(nullptr, AV_LOG_ERROR, "uncaptured FFmpeg error\n");
    const auto console = output.str();
    for (const auto* context : { "scoped", "unscoped", "uncaptured" }) {
        require(console.find(std::string(" ") + context + " FFmpeg warning") == std::string::npos,
            "An FFmpeg warning leaked into console logging.");
        require(console.find(std::string(" ") + context + " FFmpeg error") != std::string::npos,
            "An FFmpeg error was hidden from console logging.");
    }

}

void checkMetadataBatchProgress()
{
    std::ostringstream output;
    const auto original = spdlog::default_logger();
    struct RestoreLogger
    {
        std::shared_ptr<spdlog::logger> original;
        ~RestoreLogger() { spdlog::set_default_logger(std::move(original)); }
    } restore{ original };
    auto sinks = original->sinks();
    auto capture = std::make_shared<spdlog::sinks::ostream_sink_mt>(output);
    capture->set_pattern("%v");
    sinks.push_back(capture);
    auto logger = std::make_shared<spdlog::logger>("progress-test", sinks.begin(), sinks.end());
    logger->set_level(spdlog::level::info);
    spdlog::set_default_logger(std::move(logger));

    auto progress = std::make_shared<CommonUtils::ProgressBarInfo>();
    progress->size = 52;
    progress->name = "Batch Completed.";
    for (const auto count : { 10u, 20u, 30u, 40u, 50u }) {
        progress->count = count;
        CommonUtils::show_progress_bar(progress, CommonUtils::ProgressBarType::Complete);
    }
    require(output.str().empty(), "Intermediate batches printed completed progress lines.");
    spdlog::error("progress error remains visible");
    progress->count = 52;
    CommonUtils::show_progress_bar(progress, CommonUtils::ProgressBarType::Complete);
    const auto console = output.str();
    require(console.find("progress error remains visible") != std::string::npos,
        "Progress hid an error.");
    const auto completion = console.find("[done] Scan metadata:");
    require(completion != std::string::npos && console.find("100% 52/52.") != std::string::npos &&
        console.find("[done] Scan metadata:", completion + 1) == std::string::npos,
        "Metadata completion was missing or logged more than once.");
}

void checkFailureDiagnostics()
{
    std::vector<RunLogging::Diagnostic> captured;
    RunLogging::SetDiagnosticHandler([&](RunLogging::Diagnostic diagnostic) {
        captured.push_back(std::move(diagnostic));
    });
    struct ResetHandler
    {
        ~ResetHandler() { RunLogging::SetDiagnosticHandler({}); }
    } reset;
    spdlog::error("Cannot open the requested output.");
    RunLogging::ReportDiagnostic({ "conversion-output-incomplete", "Previous output is incomplete.",
        CommonUtils::path_to_utf8(fs::path(u8"output-\u97f3")),
        { "Choose another output root." }, true });
    RunLogging::RecordError("Expected decode diagnostic remains file-only.");
    spdlog::error("Later unrelated failure.");
    require(captured.size() == 3 && captured[0].code == "operation-error" &&
        captured[0].message == "Cannot open the requested output." &&
        captured[1].code == "conversion-output-incomplete" && captured[1].chooseOutput &&
        captured[1].actions.size() == 1 && captured[1].path == CommonUtils::path_to_utf8(fs::path(u8"output-\u97f3")) &&
        captured[2].code == "operation-error" && !captured[2].chooseOutput,
        "Failure diagnostics lost guidance, leaked expected decode logs, or contaminated a later error.");
}

void checkPhaseDetail()
{
    RunLogging::PhaseProgress progress("Conversion overall test", 2);
    progress.SetDetail("Track 1/2 Encoding: [=====     ] 50%");
    progress.Advance();
    progress.Finish(false);
    progress.Finish();
}

void checkStructuredProgress()
{
    std::mutex mutex;
    std::condition_variable wake;
    std::vector<RunLogging::ProgressSnapshot> events;
    RunLogging::ConfigureOperationProgress("convert");
    RunLogging::SetProgressEventHandler([&](std::string, RunLogging::ProgressSnapshot snapshot) {
        std::lock_guard lock(mutex);
        events.push_back(std::move(snapshot));
        wake.notify_all();
    });
    {
        RunLogging::PhaseProgress progress("Encoding test", 2, "files installed", "", "conversion.execution");
        progress.SetItem({ "long path/track.flac", "Encoding", 1, 2, .5 });
        {
            std::unique_lock lock(mutex);
            require(wake.wait_for(lock, std::chrono::seconds(5), [&] {
                return events.size() >= 3;
            }), "A long file did not emit live heartbeat snapshots.");
            require(events[1].completed == 0 && events[2].completed == 0 &&
                events[1].overallFraction == events[2].overallFraction &&
                events[2].elapsedMs > events[1].elapsedMs && events[2].item &&
                events[2].item->fraction == .5,
                "Heartbeat fabricated completion or lost measured item progress.");
        }
        progress.Advance();
        progress.SetItem({ "track.flac", "Verifying audio", 2, 2, std::nullopt });
        progress.Finish(false);
    }
    require(events.back().state == "stopped" && events.back().completed == 1 &&
        events.back().total == 2 && events.back().overallFraction < 1,
        "The final progress event lost counters or claimed success.");
    for (std::size_t index = 1; index < events.size(); ++index) {
        require(events[index].sequence > events[index - 1].sequence &&
            events[index].overallFraction >= events[index - 1].overallFraction,
            "Structured progress regressed or events were reordered.");
    }
    RunLogging::ConfigureOperationProgress("duplicates", false, 2);
    {
        RunLogging::PhaseProgress first("First copy", 2, "file steps", "", "quarantine.copy");
        first.Advance(2);
        first.Finish();
    }
    require(events.back().overallFraction > .29 && events.back().overallFraction < .3,
        "The first album consumed the budget for all quarantine selections.");
    {
        RunLogging::PhaseProgress second("Second copy", 2, "file steps", "", "quarantine.copy");
        second.Advance(2);
        second.Finish();
    }
    require(events.back().overallFraction > .59 && events.back().overallFraction < .6,
        "Quarantine progress did not accumulate across albums.");
    RunLogging::ConfigureOperationProgress("catalog");
    {
        RunLogging::PhaseProgress discovery("Discovery", std::nullopt, "entries", "", "scan.discovery");
        require(events.back().overallFraction == 0 && !events.back().total && events.back().sequence == 1,
            "A new request retained old progress or invented a discovery denominator.");
        discovery.SetEstimatedFraction(.5);
        discovery.SetEstimatedFraction(.2);
        {
            std::unique_lock lock(mutex);
            require(wake.wait_for(lock, std::chrono::seconds(3), [&] {
                return events.back().estimatedFraction == .5;
            }), "A layout estimate was not reported or regressed.");
            require(!events.back().total && events.back().overallFraction > .024 &&
                events.back().overallFraction < .026,
                "A discovery estimate did not advance its weighted budget without inventing a total.");
            require(wake.wait_for(lock, std::chrono::seconds(6), [&] {
                return events.back().estimatedFraction == .5 && events.back().etaMs.has_value();
            }), "An unknown-total phase did not report an ETA from its layout estimate.");
        }
        discovery.Finish();
    }
    {
        RunLogging::PhaseProgress parent("Metadata", 2, "tracks", "", "scan.metadata");
        RunLogging::PhaseProgress child("Publication", std::nullopt, "manifest", "", "scan.publication");
        {
            std::unique_lock lock(mutex);
            const auto start = events.size() - 1;
            require(wake.wait_for(lock, std::chrono::seconds(5), [&] {
                return events.size() >= start + 2;
            }), "Nested progress did not emit a heartbeat.");
            for (auto index = start; index < events.size(); ++index)
                require(events[index].phase == "scan.publication",
                    "An older parent heartbeat replaced the current nested stage.");
        }
        child.Finish();
        parent.Finish(false);
        require(events.back().phase == "scan.metadata" && events.back().state == "stopped" &&
            events.back().completed == 0 && events.back().overallFraction < 1,
            "Finishing nested work completed its unfinished parent.");
    }
    RunLogging::ConfigureOperationProgress("convert", false, 0, .6);
    {
        RunLogging::PhaseProgress discovery("Discovery", std::nullopt, "entries", "", "conversion.discovery");
        require(events.back().overallFraction > .50 && events.back().overallFraction < .52,
            "A resumed job restarted its overall progress at zero.");
        discovery.Finish();
        require(events.back().overallFraction > .50 && events.back().overallFraction < .52,
            "Repeated resume discovery moved the overall progress backwards or past the saved work.");
    }
    {
        RunLogging::PhaseProgress execution("Conversion overall", 10, "files", "", "conversion.execution");
        execution.AddResumed(6);
        execution.Finish(false);
        require(events.back().completed == 6 && events.back().total == 10 &&
            events.back().overallFraction > .55 && events.back().overallFraction < .57,
            "Resumed items were not counted against the original total.");
    }
    RunLogging::SetProgressEventHandler({});
    const auto count = events.size();
    {
        RunLogging::PhaseProgress detached("Detached", 0);
        detached.Finish();
    }
    require(events.size() == count, "Progress outlived the request callback.");
}

void checkSharedItemProgress()
{
    std::mutex mutex;
    std::condition_variable wake;
    std::vector<RunLogging::ProgressSnapshot> events;
    RunLogging::ConfigureOperationProgress("repair");
    RunLogging::SetProgressEventHandler([&](std::string, RunLogging::ProgressSnapshot snapshot) {
        std::lock_guard lock(mutex);
        events.push_back(std::move(snapshot));
        wake.notify_all();
    });
    {
        RunLogging::PhaseProgress progress("Repair inspection", 2, "files", "", "repair.inspection");
        progress.SetSharedItem({ "long.flac", "Strict decode", {}, {}, .4 });
        progress.SetSharedItem({ "other.flac", "Inspecting", {}, {}, {} });
        {
            std::unique_lock lock(mutex);
            require(wake.wait_for(lock, std::chrono::seconds(3), [&] {
                return !events.empty() && events.back().item &&
                    events.back().item->path == "long.flac" && events.back().item->fraction == .4;
            }), "A competing file displaced a fresh measured item.");
            require(wake.wait_for(lock, std::chrono::seconds(4), [&] {
                return events.back().item && events.back().item->path == "long.flac" &&
                    !events.back().item->fraction;
            }), "A stale measured fraction remained visible on heartbeats.");
        }
        progress.SetSharedItem({ "other.flac", "Inspecting", {}, {}, {} });
        progress.Finish();
        std::lock_guard lock(mutex);
        require(events.back().item && events.back().item->path == "other.flac",
            "A stale measured item prevented another file from being displayed.");
    }
    RunLogging::SetProgressEventHandler({});
}

#ifdef _WIN32
void checkInteractiveProgress()
{
    const auto output = GetStdHandle(STD_OUTPUT_HANDLE);
    const auto position = [&] {
        CONSOLE_SCREEN_BUFFER_INFO info{};
        require(GetConsoleScreenBufferInfo(output, &info) != 0, "A real console is required.");
        return info.dwCursorPosition;
    };
    RunLogging::PhaseProgress progress("Conversion overall", 2);
    const auto initial = position();
    const auto requireTrackPercentage = [&](const wchar_t* expected) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
        do {
            wchar_t line[80]{};
            DWORD copied = 0;
            require(ReadConsoleOutputCharacterW(output, line, 80, { 0, initial.Y }, &copied) != 0,
                "Could not read the live progress row.");
            if (std::wstring_view(line, copied).find(expected) != std::wstring_view::npos) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        } while (std::chrono::steady_clock::now() < deadline);
        require(false, "An intermediate track percentage was not displayed before the next timer tick.");
    };
    progress.SetDetail("Track 1/2 [==        ] 25%");
    requireTrackPercentage(L"25%");
    progress.SetDetail("Track 1/2 [=====     ] 50% - " +
        CommonUtils::path_to_utf8(fs::path(u8"album-\u97f3-\U0001f3b5-")) + std::string(200, 'x'));
    requireTrackPercentage(L"50%");
    std::this_thread::sleep_for(std::chrono::milliseconds(1200));
    require(position().Y == initial.Y, "Long track progress wrapped onto another console row.");
    spdlog::error("readable error during track progress");
    const auto afterError = position();
    require(afterError.Y == initial.Y + 1, "An error was not written on its own console row.");
    progress.SetDetail("Track 2/2 Verifying metadata");
    progress.Advance();
    std::this_thread::sleep_for(std::chrono::milliseconds(1200));
    require(position().Y == afterError.Y, "Progress after an error created another console row.");
    progress.SetDetail({});
    progress.Finish(false);
}
#endif
}

int main(int argc, char** argv)
{
    auto testName = fs::path(u8"afc-log-\u97f3-");
    testName += std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    const auto testDirectory = fs::temp_directory_path() / testName;
    try {
        require(fs::create_directory(testDirectory), "Could not create session-log test directory.");
#ifdef _WIN32
        if (argc == 2 && std::string_view(argv[1]) == "--interactive-progress") {
            require(RunLogging::Start("progress-console-test", testDirectory), "Could not start progress logger.");
            checkInteractiveProgress();
            RunLogging::Finish(0);
            spdlog::shutdown();
            fs::remove_all(testDirectory);
            return 0;
        }
#else
        (void)argc;
        (void)argv;
#endif

        const auto oldLog = testDirectory / "afc-expired.log";
        const auto unrelatedLog = testDirectory / "unrelated.log";
        const auto activeLog = testDirectory / "afc-active.log";
        for (const auto& file : { oldLog, unrelatedLog, activeLog }) {
            std::ofstream(file) << "retain only if not expired or active";
            fs::last_write_time(file, fs::file_time_type::clock::now() - std::chrono::hours(24 * 31));
        }
        auto marker = activeLog;
        marker += ".active";
#ifdef _WIN32
        std::ofstream(marker) << _getpid();
#else
        std::ofstream(marker) << getpid();
#endif
        require(RunLogging::Start("logging-test", testDirectory),
            "Could not start the session logger.");
        require(!fs::exists(oldLog), "Expired owned log was not pruned.");
        require(fs::exists(activeLog) && fs::exists(marker),
            "An active log was pruned.");
        require(fs::exists(unrelatedLog), "Retention pruned an unrelated log.");
        const auto infoLog = RunLogging::CurrentLogPath();
        require(infoLog.has_value(), "Session log path was not returned.");
        RunLogging::SetFileLevel(spdlog::level::info);
        spdlog::debug("debug detail excluded");
        spdlog::info("session info retained");
        require(RunLogging::RecordError("file-only error detail retained"),
            "File-only errors should be retained at the info threshold.");
        require(RunLogging::RecordWarning("file-only warning detail retained"),
            "File-only warnings should be retained at the info threshold.");
        checkFfmpegDiagnosticRouting();
        checkMetadataBatchProgress();
        checkPhaseDetail();
        checkStructuredProgress();
        checkSharedItemProgress();
        checkFailureDiagnostics();
        RunLogging::ShowProgress("transient progress 1/100");
        RunLogging::ShowProgress("transient progress 100/100");
        spdlog::warn("session warning retained");
        RunLogging::ShowProgress("transient progress after warning");
        RunLogging::ClearProgress();
        RunLogging::Finish(0);
        auto activeMarker = *infoLog;
        activeMarker += ".active";
        require(!fs::exists(activeMarker),
            "Completed session retained its active marker.");
        spdlog::shutdown();

        const auto infoContent = readFile(*infoLog);
        require(infoContent.find("Conversion overall test: 1/2 files (50%) | Track 1/2 Encoding: [=====     ] 50%")
                != std::string::npos && infoContent.find("[stopped]") != std::string::npos,
            "Phase detail lost the current track or treated partial progress as completion.");
        require(infoContent.find("Conversion overall test: 2/2") == std::string::npos,
            "Encoding progress advanced the installed-file count.");
        require(infoContent.find("Request started: logging-test") != std::string::npos,
            "Session start was not recorded.");
        require(infoContent.find("session info retained") != std::string::npos &&
            infoContent.find("session warning retained") != std::string::npos,
            "Configured session details or warning were not recorded.");
        require(infoContent.find("debug detail excluded") == std::string::npos,
            "The detailed file-log threshold was not applied.");
        require(infoContent.find("file-only error detail retained") != std::string::npos,
            "File-only error details were not recorded.");
        require(infoContent.find("file-only warning detail retained") != std::string::npos,
            "File-only warning details were not recorded.");
        for (const auto* context : { "scoped", "unscoped", "uncaptured" }) {
            require(infoContent.find(std::string(" ") + context + " FFmpeg warning") != std::string::npos &&
                infoContent.find(std::string(" ") + context + " FFmpeg error") != std::string::npos,
                "The session log lost FFmpeg warning/error details.");
        }
        require(infoContent.find("transient progress") == std::string::npos &&
            infoContent.find('\x1b') == std::string::npos,
            "Transient progress or terminal control characters leaked into the session log.");

        require(RunLogging::Start("trace-test", testDirectory),
            "Could not start a second request logger.");
        const auto traceLog = RunLogging::CurrentLogPath();
        require(traceLog.has_value() && *traceLog != *infoLog,
            "Each request must receive a unique log file.");
        RunLogging::SetFileLevel(spdlog::level::trace);
        spdlog::debug("trace request detail");
        RunLogging::Finish(0);
        spdlog::shutdown();
        require(readFile(*traceLog).find("trace request detail") != std::string::npos,
            "The trace threshold did not retain detailed diagnostics.");

        require(RunLogging::Start("off-test", testDirectory),
            "Could not start a request with logging disabled.");
        const auto offLog = RunLogging::CurrentLogPath();
        RunLogging::SetFileLevel(spdlog::level::off);
        spdlog::info("disabled detail");
        require(!RunLogging::RecordError("disabled error detail"),
            "Disabled error logging should report that file-only details are unavailable.");
        require(!RunLogging::RecordWarning("disabled warning detail"),
            "Disabled warning logging should report that file-only details are unavailable.");
        RunLogging::Finish(1);
        spdlog::shutdown();
        require(offLog.has_value() && readFile(*offLog).find("Request finished: failed") != std::string::npos,
            "A failed request did not retain its finish status when detail logging was disabled.");
        require(readFile(*offLog).find("disabled detail") == std::string::npos,
            "An off threshold did not suppress ordinary details.");
        require(readFile(*offLog).find("disabled error detail") == std::string::npos,
            "An off threshold did not suppress file-only error details.");
        require(readFile(*offLog).find("disabled warning detail") == std::string::npos,
            "An off threshold did not suppress file-only warning details.");

        const char* arguments[] = {
            "AudioLibraryToolkit", "catalog", "library", "--log-level", "trace"
        };
        CommandLineOptions options;
        require(ParseCommandLine(5, arguments, options) == 1 && options.logLevel == "trace",
            "The CLI did not accept the detailed log-level override.");

        require(!RunLogging::Start("unwritable", unrelatedLog),
            "A file was accepted as the session log directory.");
        require(!RunLogging::CurrentLogPath(), "A failed log start reported an available path.");
        require(!RunLogging::RecordError("unavailable error detail"),
            "A failed log start accepted file-only error details.");
        require(!RunLogging::RecordWarning("unavailable warning detail"),
            "A failed log start accepted file-only warning details.");
        RunLogging::Finish(1);
        spdlog::shutdown();
        fs::remove_all(testDirectory);
        return 0;
    }
    catch (const std::exception& error) {
        spdlog::shutdown();
        std::error_code cleanupError;
        fs::remove_all(testDirectory, cleanupError);
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
