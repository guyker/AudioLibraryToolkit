#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>
#include <rapidjson/fwd.h>

// Persistent pause/resume support for long library operations (F-014). Source trees are never written.
// Per-user registry (discovery index), outside source and output trees:
//   <state>/jobs/<jobId>/job.json      job record (atomic replace)
// Convert and repair keep the authoritative run state inside their output's in-progress marker, so it
// travels with the partial output and disappears with the marker on completion:
//   <output>/<marker>/run.json         marker identity (job id); resume refuses a marker of another run
//   <output>/<marker>/journal.jsonl    append-only, CRC-protected event lines
//   <output>/<marker>/lock             held exclusively while a process runs the job
// A scan publishes nothing before it completes and has no output marker; its journal, lock and staged
// checkpoint stay in <state>/jobs/<jobId>/.
namespace Jobs {

enum class PauseScope { None = 0, Album = 1, Item = 2, Immediate = 3 };

const char* PauseScopeKey(PauseScope scope);
std::optional<PauseScope> ParsePauseScope(const std::string& key);

// Process-wide pause request. Workers poll it before claiming the next item.
class PauseController
{
public:
    // Raises the requested scope; a narrower request never lowers an earlier wider one.
    static void Request(PauseScope scope, const std::string& reason);
    static PauseScope Requested();
    static std::string Reason();
    static void Reset();
    // Ctrl+C while a job is active: 1st pauses after the current album, 2nd after the current
    // item, 3rd exits immediately (the journal keeps the job resumable). Outside a job Ctrl+C is unchanged.
    static void InstallInterruptHandler();
};

// RAII for an active job on the calling thread: clears pause requests, routes Ctrl+C to the
// pause controller and keeps the system awake (Windows) until destruction.
class ScopedJobActivity
{
public:
    ScopedJobActivity();
    ~ScopedJobActivity();
    ScopedJobActivity(const ScopedJobActivity&) = delete;
    ScopedJobActivity& operator=(const ScopedJobActivity&) = delete;
};

// Requests an item-scope pause when the output volume is missing or below the free-space threshold.
// Returns false when a pause was requested.
bool CheckOutputResources(const std::filesystem::path& output);
inline constexpr std::uintmax_t MinimumFreeBytes = 1ull << 30;

// Binds an executed operation to a persistent job. An empty id disables journaling (previews, tests).
struct JobBinding
{
    std::string id;
    std::string invocation;
    std::string fingerprint;
    bool resume{ false };
    bool acceptChanges{ false };
    // Exclude poison-item suspects recorded by earlier interrupted sessions.
    bool skipSuspects{ false };
    // Output-relative targets restricted to by a failed-items retry.
    std::vector<std::string> retryItems;
    std::string catalogReservation;
};

struct JobRecord
{
    std::string id;
    std::string operation;   // convert | repair | scan
    std::string state;       // running | paused | failed | failed-items (persisted); interrupted | stale derived
    std::string input;
    std::string output;      // output folder holding the in-progress marker (UTF-8)
    std::string invocation;  // JSON object text: the original request, replayed on resume
    std::string fingerprint; // configuration + invocation fingerprint; resume refuses a mismatch
    std::string catalogReservation; // Canonical database and stable library identity.
    std::string created;
    std::string updated;
    std::string pauseReason;
    std::string lastItem;
    std::uint64_t pid{ 0 };
    std::size_t sessions{ 0 };
    std::size_t total{ 0 };
    std::size_t completed{ 0 };
    std::size_t failed{ 0 };
    std::vector<std::string> failedItems;
    std::vector<std::string> retryItems;
    // Derived by List/Load: running | paused | interrupted | failed | failed-items | stale.
    std::string status;
    std::vector<std::string> suspects;
};

std::filesystem::path StateDirectory();
std::string NewJobId(const std::string& operation);
std::string NowUtc();
std::string Fingerprint(const std::string& text);

bool SaveRecord(const JobRecord& record);
std::optional<JobRecord> LoadRecord(const std::string& id);
// All recorded jobs, newest first, with status and suspects derived.
std::vector<JobRecord> ListRecords();
// Unfinished job whose output folder is output (same operation), if any.
std::optional<JobRecord> FindByOutput(const std::filesystem::path& output, const std::string& operation);
// Removes a job's state; refuses a job that another process is running.
bool RemoveRecord(const std::string& id, std::string& error);
bool IsRunning(const std::string& id);
std::string RecordJson(const JobRecord& record);

struct CatalogReservationTarget
{
    std::string key;
    std::filesystem::path root;
};

// Holds the reservation registry lock for the duration of one confirmed copy.
void WithCatalogCopyLease(const std::vector<CatalogReservationTarget>& targets,
    const std::function<void()>& copy);

struct InstalledEntry
{
    std::string source;
    std::uint64_t size{ 0 };
    std::int64_t modified{ 0 };
    std::int64_t sourceModified{ 0 };
};

struct JournalState
{
    // Item keys are output-relative generic UTF-8 targets.
    // Installed target -> installation evidence (entry.source is the input-relative source).
    std::map<std::string, InstalledEntry> installed;
    std::set<std::string> failed;
    // Scan source-relative path -> serialized MediaRecord, saved as each track completes.
    std::map<std::string, std::string> scanned;
    // Items in flight in each of the last two consecutive interrupted sessions (poison-item guard).
    std::set<std::string> suspects;
    std::string lastStarted;
    std::size_t sessions{ 0 };
    std::size_t interruptedSessions{ 0 };
    bool tornTail{ false };
};

// Suspect detection for repeated abnormal stops needs session evidence, not serialized scan records.
// A scan visitor consumes validated records in journal order without retaining serialized copies.
JournalState LoadJournal(const std::string& id, bool includeScanRecords = false,
    const std::function<void(const std::string&, const rapidjson::Value&)>& scanVisitor = {});
// Journal item key of path: relative to root, generic separators, UTF-8.
std::string ItemKey(const std::filesystem::path& root, const std::filesystem::path& path);
std::int64_t FileTimeValue(const std::filesystem::file_time_type& time);

// Exclusive owner of a job while it runs: holds the lock and appends journal events.
class Journal
{
public:
    Journal();
    ~Journal();
    Journal(const Journal&) = delete;
    Journal& operator=(const Journal&) = delete;

    // directory must exist: the output marker (convert/repair) or the job state directory (scan).
    bool Open(const std::string& id, const std::filesystem::path& directory, std::string& error);
    bool IsOpen() const;
    const std::string& Id() const { return _id; }
    bool SessionStarted();
    bool Started(const std::string& source);
    bool Installed(const std::string& target, const InstalledEntry& entry);
    bool Failed(const std::string& source);
    bool Scanned(const std::string& source, const std::string& record);
    bool SessionEnded(const std::string& status);
    void CloseFile();
    void Close();

private:
    bool Append(const std::string& json);

    std::string _id;
    std::mutex _mutex;
    std::FILE* _file{ nullptr };
#ifdef _WIN32
    void* _lock{ nullptr };
#else
    int _lock{ -1 };
#endif
};

// Lifetime of one execution session of a job: record updates, journal and final disposition.
class JobRun
{
public:
    JobRun() = default;
    // An active run that was neither paused nor finished ends as Abort() decides.
    ~JobRun();
    JobRun(const JobRun&) = delete;
    JobRun& operator=(const JobRun&) = delete;
    // operation: convert | repair | scan. total counts every item of the job; completed those already done.
    bool Begin(const JobBinding& binding, const std::string& operation, const std::filesystem::path& input,
        const std::filesystem::path& output, std::size_t total, std::size_t completed, std::string& error);
    bool Active() const { return _active; }
    Journal& Log() { return _journal; }
    const JobRecord& Record() const { return _record; }
    // Update the discovered item count when an operation cannot know its total before enumeration.
    bool SetTotal(std::size_t total, std::optional<std::size_t> completed = std::nullopt);
    // Thread-safe progress; persists the record at most every few seconds for crash reporting.
    void Progress(const std::string& lastItem, bool failed);
    bool Paused(const std::string& reason);
    // completed / abandoned: the record is removed; failed-items: kept for "retry failed";
    // failed: kept while the output still carries its marker (resumable).
    bool Finished(const std::string& status);
    // Ends a run that stopped early: "failed" (resumable) while the output marker remains, else "abandoned".
    bool Abort();

private:
    bool SaveLocked();

    Journal _journal;
    JobRecord _record;
    std::mutex _mutex;
    std::int64_t _lastSave{ 0 };
    std::size_t _sessionItems{ 0 };
    bool _active{ false };
};

// In-progress marker name inside the output folder of a convert/repair operation.
const char* MarkerName(const std::string& operation);
// Directory holding a job's journal and lock: the output marker (convert/repair) or the job state directory (scan).
std::filesystem::path JournalDirectory(const std::string& operation, const std::filesystem::path& output,
    const std::string& id);
// Removes the job files (run.json, journal, lock) from an output marker; the marker itself is kept.
void RemoveMarkerJobFiles(const std::filesystem::path& marker);
// Completed staged catalog batches of a scan job, reused as a metadata cache on resume.
std::filesystem::path ScanCheckpointDirectory(const std::string& id);
// Observer notified whenever a job session begins (the worker reports the job id to its client).
void SetJobStartedHandler(std::function<void(const JobRecord&, bool resumed)> handler);

}
