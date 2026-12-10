#include "CatalogDatabase.h"

#include "AlbumCollection.h"
#include "CommonUtils.h"
#include "DecodeAnalyzer.h"
#include "MediaRecordJson.h"
#include "MediaTrack.h"
#include "PlatformUtils.h"
#include "RunLogging.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <filesystem>
#include <format>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>

#include <spdlog/spdlog.h>
#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

namespace {

class MassRemovalRefused final : public std::runtime_error
{
public:
    using std::runtime_error::runtime_error;
};

struct Database
{
    sqlite3* handle{ nullptr };
    ~Database() { Close(); }

    int Close()
    {
        if (handle == nullptr) return SQLITE_OK;
        const int result = sqlite3_close(handle);
        if (result == SQLITE_OK) handle = nullptr;
        return result;
    }
};

struct Statement
{
    sqlite3_stmt* handle{ nullptr };
    Statement() = default;
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;
    Statement(Statement&& other) noexcept : handle(std::exchange(other.handle, nullptr)) {}
    Statement& operator=(Statement&& other) noexcept
    {
        if (this != &other) {
            if (handle != nullptr) sqlite3_finalize(handle);
            handle = std::exchange(other.handle, nullptr);
        }
        return *this;
    }
    ~Statement() { if (handle != nullptr) sqlite3_finalize(handle); }
};

void checkSqlite(int result, sqlite3* db, std::string_view operation)
{
    if (result != SQLITE_OK) {
        throw std::runtime_error(std::string(operation) + ": " +
            (db == nullptr ? sqlite3_errstr(result) : sqlite3_errmsg(db)));
    }
}

void execute(sqlite3* db, const char* sql)
{
    char* error = nullptr;
    const int result = sqlite3_exec(db, sql, nullptr, nullptr, &error);
    if (result != SQLITE_OK) {
        const std::string message = error == nullptr ? sqlite3_errmsg(db) : error;
        sqlite3_free(error);
        throw std::runtime_error(message);
    }
}

Statement prepare(sqlite3* db, const char* sql)
{
    Statement statement;
    checkSqlite(sqlite3_prepare_v2(db, sql, -1, &statement.handle, nullptr), db,
        "Preparing catalog database statement");
    return statement;
}

std::string objectJson(const std::string& recordJson, const char* key)
{
    rapidjson::Document document;
    document.Parse(recordJson.c_str());
    if (document.HasParseError() || !document.IsObject() ||
        !document.HasMember(key) || !document[key].IsObject()) {
        throw std::runtime_error(std::string("Catalog record is missing JSON object '") + key + "'.");
    }
    rapidjson::StringBuffer buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    document[key].Accept(writer);
    return std::string(buffer.GetString(), buffer.GetSize());
}

void bindText(sqlite3* db, sqlite3_stmt* statement, int index, std::string_view value)
{
    if (value.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)())) {
        throw std::runtime_error("Catalog text value exceeds SQLite's supported length.");
    }
    checkSqlite(sqlite3_bind_text(statement, index, value.empty() ? "" : value.data(),
        static_cast<int>(value.size()), SQLITE_TRANSIENT), db, "Binding catalog text");
}

void bindOptionalText(sqlite3* db, sqlite3_stmt* statement, int index,
    const std::optional<std::string>& value)
{
    if (value) bindText(db, statement, index, *value);
    else checkSqlite(sqlite3_bind_null(statement, index), db, "Binding NULL text");
}

template<typename T>
void bindOptionalInteger(sqlite3* db, sqlite3_stmt* statement, int index,
    const std::optional<T>& value)
{
    if (value) checkSqlite(sqlite3_bind_int64(statement, index,
        static_cast<sqlite3_int64>(*value)), db, "Binding catalog integer");
    else checkSqlite(sqlite3_bind_null(statement, index), db, "Binding NULL integer");
}

void bindOptionalDouble(sqlite3* db, sqlite3_stmt* statement, int index,
    const std::optional<double>& value)
{
    if (value) checkSqlite(sqlite3_bind_double(statement, index, *value), db,
        "Binding catalog number");
    else checkSqlite(sqlite3_bind_null(statement, index), db, "Binding NULL number");
}

void stepDone(sqlite3* db, sqlite3_stmt* statement, std::string_view operation)
{
    const int result = sqlite3_step(statement);
    if (result != SQLITE_DONE) checkSqlite(result, db, operation);
    checkSqlite(sqlite3_reset(statement), db, "Resetting catalog statement");
    checkSqlite(sqlite3_clear_bindings(statement), db, "Clearing catalog statement");
}

std::string pathUtf8(const std::filesystem::path& path)
{
    return CommonUtils::path_to_utf8(path);
}

bool isSameOrChildPath(const std::filesystem::path& candidate, const std::filesystem::path& base)
{
    auto candidatePart = candidate.begin();
    for (auto basePart = base.begin(); basePart != base.end(); ++basePart, ++candidatePart) {
        if (candidatePart == candidate.end()) return false;
#ifdef _WIN32
        const auto& left = candidatePart->native();
        const auto& right = basePart->native();
        if (CompareStringOrdinal(left.c_str(), static_cast<int>(left.size()),
                right.c_str(), static_cast<int>(right.size()), TRUE) != CSTR_EQUAL) return false;
#else
        if (*candidatePart != *basePart) return false;
#endif
    }
    return true;
}

bool samePath(const std::filesystem::path& left, const std::filesystem::path& right)
{
    return isSameOrChildPath(left, right) && isSameOrChildPath(right, left);
}

std::string pathString(const std::filesystem::path& path)
{
    auto value = pathUtf8(path);
    std::ranges::replace(value, '\\', '/');
    return value;
}

std::string utcNow()
{
    const auto now = std::chrono::system_clock::now();
    return std::format("{:%FT%TZ}", now);
}

std::string newScanId()
{
    return std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
}

std::string unitFor(std::string_view column)
{
    if (column.ends_with("_bytes") || column == "size_bytes") return "bytes";
    if (column.ends_with("_seconds")) return "seconds";
    if (column == "sample_rate_hz") return "Hz";
    if (column == "bit_rate_kbps") return "kbps";
    if (column == "declared_bits_per_sample") return "bits";
    return {};
}

std::string humanize(std::string_view value)
{
    std::string result(value);
    std::ranges::replace(result, '_', ' ');
    if (!result.empty()) {
        result.front() = static_cast<char>(std::toupper(static_cast<unsigned char>(result.front())));
    }
    return result;
}

std::string columnHint(std::string_view table, std::string_view column)
{
    if (column == "id" || column == "file_id" || column == "album_id" ||
        column == "library_id" || column == "finding_id") {
        return "Internal relational key only; do not treat this value as a stable external file identity.";
    }
    if (column == "relative_path") {
        return "Stable file identity is the pair (library_id, relative_path); paths use '/' separators.";
    }
    if (column == "record_json") {
        return "Canonical media record for lossless round-trip; prefer normalized indexed columns for filtering.";
    }
    if (column == "sha256" || column == "pcm_hash" || column == "fingerprint") {
        return "NULL means this measurement was not computed; it does not mean the file has no value.";
    }
    if (column == "value" && table == "tags") {
        return "A value read from embedded metadata; it is a claimed tag, not a measured audio property.";
    }
    if (column == "status" || column == "analysis_status" || column == "decode_support") {
        return "Interpret the status literally; not_run and unsupported are not successful validation.";
    }
    return "Stored catalog value; NULL for optional properties means unknown or not supplied by the reader.";
}

std::string objectDescription(std::string_view object)
{
    static const std::map<std::string_view, std::string_view> descriptions{
        { "libraries", "A stable library identity and its current root and catalog profile." },
        { "library_roots", "Root locations previously used by a stable library identity." },
        { "catalog_runs", "History of catalog publications, including partial refreshes in schema v4." },
        { "albums", "A discovered album directory and its lifecycle state." },
        { "files", "One audio file record and its lifecycle state." },
        { "current_albums", "Albums not removed or excluded from the current catalog state." },
        { "current_files", "Files not removed or excluded from the current catalog state." },
        { "tags", "Normalized, searchable tag values; repeated values have separate ordinals." },
        { "raw_tags", "Source-scoped native tag entries retained independently of normalization." },
        { "pictures", "Embedded picture descriptors; picture bytes are not stored in the database." },
        { "chapters", "Chapter boundaries and timing for a media file." },
        { "chapter_tags", "Repeated tag values associated with a chapter." },
        { "measurements", "Measured integrity or signal results; tag claims are not measurements." },
        { "findings", "Validation or heuristic findings, with evidence and confidence." },
        { "v_tracks", "One-row-per-file convenience view with common searchable tags." },
        { "v_findings", "Findings joined to their file or album path." },
        { "v_albums", "Album counts and technical summary for library browsing." }
    };
    const auto found = descriptions.find(object);
    return found == descriptions.end() ? humanize(object) : std::string(found->second);
}

void addSchemaDocs(sqlite3* db)
{
    auto insert = prepare(db,
        "INSERT OR REPLACE INTO schema_docs "
        "(object_name, column_name, description, unit, value_kind, example, ai_hint) "
        "VALUES (?, ?, ?, ?, ?, ?, ?);");

    static constexpr std::array objects{
        "libraries", "library_roots", "catalog_runs", "albums", "files", "current_albums",
        "current_files", "tags", "raw_tags", "pictures", "chapters",
        "chapter_tags", "measurements", "findings", "schema_docs", "enum_docs",
        "catalog_meta", "v_tracks", "v_findings", "v_albums", "library_status"
    };
    for (const char* object : objects) {
        bindText(db, insert.handle, 1, object);
        bindText(db, insert.handle, 2, "");
        bindText(db, insert.handle, 3, objectDescription(object));
        bindText(db, insert.handle, 4, "");
        bindText(db, insert.handle, 5, "object");
        bindText(db, insert.handle, 6, "");
        bindText(db, insert.handle, 7, "See catalog_meta.ai_guide before interpreting this object.");
        stepDone(db, insert.handle, "Writing schema documentation");

        const std::string sql = std::string("PRAGMA table_info(\"") + object + "\");";
        auto columns = prepare(db, sql.c_str());
        while (true) {
            const int result = sqlite3_step(columns.handle);
            if (result == SQLITE_DONE) break;
            if (result != SQLITE_ROW) {
                checkSqlite(result, db, "Reading catalog schema columns");
            }
            const auto* nameValue = sqlite3_column_text(columns.handle, 1);
            const auto* typeValue = sqlite3_column_text(columns.handle, 2);
            const std::string name = nameValue == nullptr ? "" :
                reinterpret_cast<const char*>(nameValue);
            const std::string type = typeValue == nullptr ? "" :
                reinterpret_cast<const char*>(typeValue);
            if (name.empty()) continue;
            bindText(db, insert.handle, 1, object);
            bindText(db, insert.handle, 2, name);
            bindText(db, insert.handle, 3, humanize(name) + " stored for " + object + ".");
            bindText(db, insert.handle, 4, unitFor(name));
            bindText(db, insert.handle, 5, type);
            bindText(db, insert.handle, 6, type.find("INT") != std::string::npos ? "0" :
                type.find("REAL") != std::string::npos ? "0.0" : "text");
            bindText(db, insert.handle, 7, columnHint(object, name));
            stepDone(db, insert.handle, "Writing column documentation");
        }
    }
}

void addEnumDocs(sqlite3* db)
{
    auto insert = prepare(db,
        "INSERT OR REPLACE INTO enum_docs (domain, value, meaning, ai_hint) VALUES (?, ?, ?, ?);");
    const std::array values{
        std::tuple{"schema_version", "3", "Shared catalog schema without partial refreshes.", "The first scoped publication upgrades v3 to v4."},
        std::tuple{"schema_version", "4", "Shared catalog schema supporting partial refreshes.", "Older workers cannot open v4."},
        std::tuple{"scope_kind", "full", "A complete import of one library root.", "Reconcile all paths using filesystem evidence."},
        std::tuple{"scope_kind", "partial", "A complete scan of the included folders of one library.", "Never reconcile paths under an explicit exclusion."},
        std::tuple{"run_status", "committed", "The complete library snapshot was atomically published.", "Only committed runs represent current catalog state."},
        std::tuple{"removed_reason", "not_found", "The row was absent from a successful complete full-library import.", "Soft removal preserves history."},
        std::tuple{"scan_tier", "catalog", "Tags and container properties were collected.", "Decode and signal measurements may remain not_run."},
        std::tuple{"scan_tier", "integrity", "Full decode and deterministic integrity checks were requested.", "Only fields with status ok are verified."},
        std::tuple{"scan_tier", "analysis", "Integrity and signal analysis were requested.", "Heuristic findings include confidence and evidence."},
        std::tuple{"decode_status", "not_run", "No full decode was performed.", "This is not a pass."},
        std::tuple{"decode_status", "verified", "Full decode completed successfully.", "See measurement rows for checks and versions."},
        std::tuple{"decode_status", "failed", "Decode or integrity verification failed.", "Inspect findings and error evidence."},
        std::tuple{"support", "supported", "The requested metadata interface is available.", "Does not imply byte-complete native inventory."},
        std::tuple{"support", "partial", "Only part of the native inventory is exposed.", "Do not interpret as lossless preservation."},
        std::tuple{"support", "unsupported", "The reader does not inspect this data.", "Unknown is not equivalent to absent."},
        std::tuple{"analysis_status", "complete", "Requested analysis completed.", "Read measurement methods and units."},
        std::tuple{"analysis_status", "partial", "Some requested measurements are unavailable.", "Consult per-measurement status."},
        std::tuple{"analysis_status", "failed", "Requested analysis encountered an error.", "Consult findings and diagnostics."},
        std::tuple{"analysis_status", "not_run", "Analysis was not requested or performed.", "Never treat this as a clean result."},
        std::tuple{"measurement_status", "ok", "A measurement was obtained.", "Only this status has a trustworthy value."},
        std::tuple{"measurement_status", "absent", "The source contains no such value.", "This differs from not_run."},
        std::tuple{"measurement_status", "unavailable", "The value could not be determined.", "Do not substitute zero."},
        std::tuple{"measurement_status", "failed", "The measurement attempt failed.", "Use the diagnostic evidence."},
        std::tuple{"measurement_status", "unsupported", "The reader or decoder cannot measure this value.", "Unknown is not equivalent to absent."},
        std::tuple{"measurement_status", "not_run", "The measurement was not requested or performed.", "Never treat this as a pass."},
        std::tuple{"finding_severity", "error", "A verified problem affecting interpretation or use.", "Read evidence before acting."},
        std::tuple{"finding_severity", "warning", "A concern or heuristic, not necessarily a defect.", "Respect confidence."},
        std::tuple{"finding_severity", "info", "Contextual information without a failure claim.", "Do not treat as an error."},
        std::tuple{"finding_confidence", "low", "Weak evidence for a finding.", "Treat as a hypothesis."},
        std::tuple{"finding_confidence", "medium", "Moderate evidence for a finding.", "Review supporting evidence."},
        std::tuple{"finding_confidence", "high", "Strong evidence for a finding.", "Still retain the stated evidence and method."},
        std::tuple{"finding_code", "MISSING_TITLE", "No non-empty title tag was found.", "A missing tag is not proof the audio has no title."},
        std::tuple{"finding_code", "MISSING_ARTIST", "No non-empty artist tag was found.", "Review raw_tags for alternate source-specific fields."},
        std::tuple{"finding_code", "MISSING_ALBUM", "No non-empty album tag was found.", "A folder name is not an embedded album claim."},
        std::tuple{"finding_code", "INVALID_TRACK_NUMBER", "Track numbering is not a positive n[/total] value.", "Check the raw tag and source format."},
        std::tuple{"finding_code", "INVALID_DISC_NUMBER", "Disc numbering is not a positive n[/total] value.", "Check the raw tag and source format."},
        std::tuple{"finding_code", "NON_ISO_DATE", "A normalized date is not a valid partial or full ISO date.", "Accepted forms are YYYY, YYYY-MM, or YYYY-MM-DD."},
        std::tuple{"finding_code", "INVALID_MUSICBRAINZ_ID", "A MusicBrainz identifier is not a canonical UUID.", "Treat the embedded ID as an unverified claim."},
        std::tuple{"finding_code", "INVALID_ISRC", "An ISRC does not match the 12-character ISO 3901 structure.", "Treat the embedded ID as an unverified claim."},
        std::tuple{"finding_code", "INVALID_BARCODE", "A barcode does not have a supported EAN/UPC/GTIN length or valid check digit.", "Treat the embedded code as an unverified claim."},
        std::tuple{"finding_code", "INCONSISTENT_ALBUM_TAG_album", "Album tag values differ within one album folder.", "Review per-track raw_tags; no value is chosen as authoritative."},
        std::tuple{"finding_code", "INCONSISTENT_ALBUM_TAG_albumArtists", "Album-artist tag values differ within one album folder.", "Review per-track raw_tags; no value is chosen as authoritative."},
        std::tuple{"finding_code", "INCONSISTENT_ALBUM_TAG_releaseDate", "Release-date tag values differ within one album folder.", "Review per-track raw_tags; no value is chosen as authoritative."},
        std::tuple{"finding_code", "INCONSISTENT_ALBUM_TAG_label", "Label tag values differ within one album folder.", "Review per-track raw_tags; no value is chosen as authoritative."},
        std::tuple{"finding_code", "DUPLICATE_TRACK_NUMBER", "More than one track on a disc has the same normalized track number.", "Inspect the track tags; no file is automatically renamed or discarded."},
        std::tuple{"finding_code", "TRACK_NUMBER_GAP", "Track numbers are missing between the lowest and highest number on a disc.", "A gap may indicate an incomplete album rip; it is not proof of missing audio."},
        std::tuple{"finding_code", "TRACK_TOTAL_MISMATCH", "Unique track numbers on a disc do not match its declared total.", "Compare the folder contents and declared tags; partial albums can be intentional."},
        std::tuple{"finding_code", "INCONSISTENT_TRACK_TOTAL", "Tracks on a disc declare different track totals.", "Review each raw tag; the importer does not choose an authoritative total."},
        std::tuple{"finding_code", "DISC_NUMBER_GAP", "Disc numbers are missing between the lowest and highest number.", "A gap may indicate an incomplete multi-disc set."},
        std::tuple{"finding_code", "DISC_TOTAL_MISMATCH", "Distinct disc numbers do not match the declared disc total.", "Compare the folder contents and disc tags; partial sets can be intentional."},
        std::tuple{"finding_code", "INCONSISTENT_DISC_TOTAL", "Tracks declare different disc totals.", "Review each raw tag; no authoritative total is inferred."},
        std::tuple{"finding_code", "SAMPLE_COUNT_MISMATCH", "Decoded sample count differs from the declared sample count.", "This is deterministic integrity evidence, not a duration estimate."},
        std::tuple{"finding_code", "DUAL_MONO", "The decoded stereo channels are strongly correlated.", "This is a signal heuristic, not proof of duplicate channels."},
        std::tuple{"finding_code", "PHASE_INVERTED_CHANNEL", "The decoded stereo channels are strongly anti-correlated.", "Inspect audio before applying any correction."},
        std::tuple{"finding_code", "ZERO_PADDED_HIRES", "The integer samples have zero-padded low bits relative to the declared depth.", "This does not estimate effective resolution or prove mastering quality."},
        std::tuple{"finding_code", "CLIPPED_SAMPLES", "Decoded samples reached or exceeded full scale.", "Respect codec and decoder behavior; this is a sample-peak check."},
        std::tuple{"finding_code", "LARGE_DIGITAL_SILENCE", "Leading or trailing audio remained below the analyzer threshold.", "The threshold and measured interval are recorded in evidence."}
    };
    for (const auto& [domain, value, meaning, hint] : values) {
        bindText(db, insert.handle, 1, domain);
        bindText(db, insert.handle, 2, value);
        bindText(db, insert.handle, 3, meaning);
        bindText(db, insert.handle, 4, hint);
        stepDone(db, insert.handle, "Writing enum documentation");
    }
}

std::int64_t pragmaInteger(sqlite3* db, const char* sql)
{
    auto statement = prepare(db, sql);
    const int result = sqlite3_step(statement.handle);
    if (result != SQLITE_ROW) checkSqlite(result, db, "Reading catalog database state");
    return sqlite3_column_int64(statement.handle, 0);
}

bool hasObject(sqlite3* db, const char* type, const char* name)
{
    auto statement = prepare(db,
        "SELECT 1 FROM sqlite_schema WHERE type=? AND name=? LIMIT 1;");
    bindText(db, statement.handle, 1, type);
    bindText(db, statement.handle, 2, name);
    const int result = sqlite3_step(statement.handle);
    if (result != SQLITE_ROW && result != SQLITE_DONE) {
        checkSqlite(result, db, "Validating catalog schema objects");
    }
    return result == SQLITE_ROW;
}

void createSchema(sqlite3* db)
{
    execute(db, R"sql(
CREATE TABLE libraries (
 id INTEGER PRIMARY KEY, -- Internal key; not stable outside this database.
 library_uid TEXT NOT NULL UNIQUE, -- Stable configured identity, independent of name and root.
 name TEXT NOT NULL, -- Current display name.
 current_root TEXT NOT NULL UNIQUE, -- Current absolute source-library root in UTF-8.
 profile TEXT NOT NULL, -- Extraction profile used by the latest committed full run.
 scope_kind TEXT NOT NULL CHECK(scope_kind='full'), -- Supported import scope.
 lifecycle_state TEXT NOT NULL DEFAULT 'active', -- Current catalog inclusion state.
 created_utc TEXT NOT NULL,
 updated_utc TEXT NOT NULL,
 generation INTEGER NOT NULL DEFAULT 0
);
CREATE TABLE library_roots (
 library_id INTEGER NOT NULL REFERENCES libraries(id) ON DELETE CASCADE, -- Owning library.
 root TEXT NOT NULL, -- Current or historical absolute source root in UTF-8.
 first_used_utc TEXT NOT NULL, -- First committed run using this root.
 last_used_utc TEXT NOT NULL, -- Most recent committed run using this root.
 PRIMARY KEY(library_id, root)
);
CREATE TABLE catalog_runs (
 run_id TEXT PRIMARY KEY, -- Unique publication attempt.
 library_id INTEGER NOT NULL REFERENCES libraries(id) ON DELETE CASCADE, -- Published library.
 profile TEXT NOT NULL, -- Extraction profile used for this run.
 scope_kind TEXT NOT NULL CHECK(scope_kind='full'), -- Supported publication scope.
 status TEXT NOT NULL CHECK(status IN ('running','committed')), -- Transaction outcome.
 extraction_fingerprint TEXT NOT NULL, -- Reader and effective extraction settings; empty means not reusable.
 started_utc TEXT NOT NULL, -- Run start time in UTC.
 committed_utc TEXT, -- Commit time in UTC; NULL until committed.
 album_count INTEGER NOT NULL DEFAULT 0, -- Albums included in the committed snapshot.
 file_count INTEGER NOT NULL DEFAULT 0 -- Files included in the committed snapshot.
);
CREATE TABLE albums (
 id INTEGER PRIMARY KEY, -- Internal key; use library_id and relative_path externally.
 library_id INTEGER NOT NULL REFERENCES libraries(id) ON DELETE CASCADE, -- Owning library.
 relative_path TEXT NOT NULL, -- Album path relative to the library root; '/' separated.
 album_path TEXT NOT NULL, -- Source directory path retained for navigation.
 folder TEXT NOT NULL, -- Album directory leaf name; descriptive only.
 first_seen_run TEXT NOT NULL,
 last_seen_run TEXT NOT NULL,
 removed_run TEXT,
 removed_reason TEXT,
 excluded_by_config INTEGER NOT NULL DEFAULT 0 CHECK(excluded_by_config IN (0,1)),
 UNIQUE(library_id, relative_path)
);
CREATE TABLE files (
 id INTEGER PRIMARY KEY, -- Internal key; use (library_id, relative_path) as file identity.
 library_id INTEGER NOT NULL REFERENCES libraries(id) ON DELETE CASCADE, -- Owning library.
 album_id INTEGER NOT NULL REFERENCES albums(id) ON DELETE CASCADE, -- Current album grouping.
 relative_path TEXT NOT NULL, -- Stable library-relative file path, '/' separated.
 format TEXT NOT NULL, -- Detected container format; not inferred solely from extension.
 size_bytes INTEGER NOT NULL, -- Filesystem size in bytes at scan time.
 modified_utc TEXT, -- Filesystem modification time in UTC; not a content hash.
 duration_seconds REAL, -- Duration in seconds; absent means unknown.
 bit_rate_kbps INTEGER, -- Bitrate in kilobits per second when available.
 sample_rate_hz INTEGER, -- Sample rate in hertz when available.
 channels INTEGER, -- Audio channel count when available.
 declared_bits_per_sample INTEGER, -- Declared source bit depth; not effective resolution.
 total_samples INTEGER, -- Sample count if exposed by the format.
 flac_md5 TEXT, -- FLAC-declared PCM MD5; not independently verified here.
 tag_vendor TEXT, -- Vorbis-comment vendor string when present.
 support_tags TEXT NOT NULL, -- Tag-reader support state.
 native_inventory_support TEXT NOT NULL, -- Native raw inventory completeness state.
 decode_support TEXT NOT NULL, -- Full decode state; not_run is not a pass.
 chapter_support TEXT NOT NULL, -- Chapter metadata reader support state.
 analysis_status TEXT NOT NULL, -- Signal-analysis state; not_run is not a clean result.
 scan_tier TEXT NOT NULL CHECK(scan_tier IN ('catalog','integrity','analysis')), -- Requested scan tier.
 sha256 TEXT, -- Whole-file SHA-256; NULL means not computed.
 pcm_hash TEXT, -- Decoded-PCM hash; NULL means not computed.
 fingerprint TEXT, -- Optional acoustic fingerprint; NULL means not computed.
 scanned_utc TEXT NOT NULL, -- Time this record was imported, in UTC.
 first_seen_run TEXT NOT NULL,
 last_seen_run TEXT NOT NULL,
 removed_run TEXT,
 removed_reason TEXT,
 excluded_by_config INTEGER NOT NULL DEFAULT 0 CHECK(excluded_by_config IN (0,1)),
 record_json TEXT NOT NULL, -- Canonical media record for lossless round-trip.
 UNIQUE(library_id, relative_path)
);
CREATE TABLE tags (
 file_id INTEGER NOT NULL REFERENCES files(id) ON DELETE CASCADE, -- Owning audio file.
 field TEXT NOT NULL, -- Normalized searchable tag name.
 value TEXT NOT NULL, -- Embedded tag claim; not a measured property.
 ordinal INTEGER NOT NULL, -- Preserves repeated values within the normalized field.
 PRIMARY KEY(file_id, field, ordinal)
);
CREATE TABLE raw_tags (
 file_id INTEGER NOT NULL REFERENCES files(id) ON DELETE CASCADE, -- Owning audio file.
 ordinal INTEGER NOT NULL, -- Reader enumeration order, not always on-disk order.
 scope TEXT NOT NULL, -- Native metadata source such as vorbis or id3v2.4.
 key TEXT NOT NULL, -- Native key or frame identifier.
 value TEXT NOT NULL, -- Exact decoded value exposed by the reader.
 frame TEXT, -- ID3 frame identifier when applicable.
 description TEXT, -- User-text/comment description when available.
 language TEXT, -- Language qualifier when available.
 encoding INTEGER, -- Native text-encoding identifier when available.
 PRIMARY KEY(file_id, ordinal)
);
CREATE TABLE pictures (
 file_id INTEGER NOT NULL REFERENCES files(id) ON DELETE CASCADE, -- Owning audio file.
 ordinal INTEGER NOT NULL, -- Order enumerated by the reader.
 picture_type INTEGER, -- Native picture-type code.
 mime TEXT, -- Declared image MIME type.
 description TEXT, -- Embedded picture description.
 width INTEGER, -- Pixel width when exposed.
 height INTEGER, -- Pixel height when exposed.
 size_bytes INTEGER NOT NULL, -- Embedded image payload size; image bytes are not stored.
 sha256 TEXT, -- SHA-256 of the embedded image payload; NULL for unavailable or linked artwork.
 PRIMARY KEY(file_id, ordinal)
);
CREATE TABLE chapters (
 file_id INTEGER NOT NULL REFERENCES files(id) ON DELETE CASCADE, -- Owning audio file.
 ordinal INTEGER NOT NULL, -- Chapter order in the container.
 chapter_id INTEGER, -- Container chapter id.
 time_base TEXT, -- Rational time base for integer timestamps.
 start_tick INTEGER, -- Start timestamp in time-base units.
 start_seconds REAL, -- Start time in seconds.
 end_tick INTEGER, -- End timestamp in time-base units.
 end_seconds REAL, -- End time in seconds.
 PRIMARY KEY(file_id, ordinal)
);
CREATE TABLE chapter_tags (
 file_id INTEGER NOT NULL, -- Owning audio file.
 chapter_ordinal INTEGER NOT NULL, -- Ordinal of the parent chapter.
 field TEXT NOT NULL, -- Chapter tag name.
 value TEXT NOT NULL, -- Chapter tag claim.
 ordinal INTEGER NOT NULL, -- Repeated-value order.
 PRIMARY KEY(file_id, chapter_ordinal, field, ordinal),
 FOREIGN KEY(file_id, chapter_ordinal) REFERENCES chapters(file_id, ordinal) ON DELETE CASCADE
);
CREATE TABLE measurements (
 file_id INTEGER NOT NULL REFERENCES files(id) ON DELETE CASCADE, -- Owning audio file.
 kind TEXT NOT NULL, -- Measurement name and method family.
 status TEXT NOT NULL, -- ok, absent, unsupported, not_run, failed, or unavailable.
 json TEXT NOT NULL, -- Measurement payload with units and provenance.
 PRIMARY KEY(file_id, kind)
);
CREATE TABLE findings (
 finding_id INTEGER PRIMARY KEY, -- Internal key; not a stable external identifier.
 file_id INTEGER REFERENCES files(id) ON DELETE CASCADE, -- File finding target, if applicable.
 album_id INTEGER REFERENCES albums(id) ON DELETE CASCADE, -- Album finding target, if applicable.
 code TEXT NOT NULL, -- Stable finding code.
 severity TEXT NOT NULL CHECK(severity IN ('error','warning','info')), -- Finding impact classification.
 confidence TEXT NOT NULL CHECK(confidence IN ('low','medium','high')), -- Evidence confidence, not certainty.
 evidence TEXT NOT NULL, -- Human-readable evidence and measurement context.
 CHECK((file_id IS NOT NULL) != (album_id IS NOT NULL))
);
CREATE TABLE schema_docs (
 object_name TEXT NOT NULL, -- Table/view being documented.
 column_name TEXT NOT NULL, -- Empty string documents the object itself.
 description TEXT NOT NULL, -- Human-readable meaning and units.
 unit TEXT NOT NULL, -- Unit when numeric; empty when not applicable.
 value_kind TEXT NOT NULL, -- SQLite type or object marker.
 example TEXT NOT NULL, -- Representative value or an explanatory placeholder.
 ai_hint TEXT NOT NULL, -- Interpretation guidance for AI and query authors.
 PRIMARY KEY(object_name, column_name)
);
CREATE TABLE enum_docs (
 domain TEXT NOT NULL, -- Enum/status/finding-code domain.
 value TEXT NOT NULL, -- Stable allowed value.
 meaning TEXT NOT NULL, -- Human-readable meaning.
 ai_hint TEXT NOT NULL, -- Safe interpretation guidance.
 PRIMARY KEY(domain, value)
);
CREATE TABLE catalog_meta (
 key TEXT PRIMARY KEY, -- Metadata property name.
 value TEXT NOT NULL -- Schema version, tool versions, timestamps, or AI guide.
);
CREATE INDEX idx_tags_field_value ON tags(field, value); -- Search normalized tags by field/value.
CREATE INDEX idx_files_format ON files(format); -- Filter records by detected format.
CREATE INDEX idx_files_sample_rate ON files(sample_rate_hz); -- Find mixed or uncommon sample rates.
CREATE INDEX idx_findings_code ON findings(code, severity); -- Locate findings by code and impact.
CREATE VIEW current_albums AS -- Albums not removed or excluded by the current configuration.
 SELECT * FROM albums WHERE removed_run IS NULL AND excluded_by_config=0;
CREATE VIEW current_files AS -- Files in current albums that are not removed or excluded.
 SELECT f.* FROM files f JOIN current_albums a ON a.id=f.album_id
 WHERE f.removed_run IS NULL AND f.excluded_by_config=0;
CREATE VIEW v_tracks AS -- One row per file; tags remain fully available in tags.
 SELECT f.id, f.library_id, f.relative_path, f.format, f.size_bytes, f.duration_seconds,
        f.bit_rate_kbps, f.sample_rate_hz, f.channels, f.declared_bits_per_sample,
        (SELECT value FROM tags WHERE file_id=f.id AND field='title' ORDER BY ordinal LIMIT 1) AS title,
        (SELECT value FROM tags WHERE file_id=f.id AND field='album' ORDER BY ordinal LIMIT 1) AS album,
        (SELECT value FROM tags WHERE file_id=f.id AND field='artists' ORDER BY ordinal LIMIT 1) AS artist,
        (SELECT value FROM tags WHERE file_id=f.id AND field='albumArtists' ORDER BY ordinal LIMIT 1) AS album_artist,
        f.decode_support, f.analysis_status
 FROM current_files f;
CREATE VIEW v_findings AS -- Findings joined to their file or album path.
 SELECT x.finding_id, x.code, x.severity, x.confidence, x.evidence,
        f.relative_path, a.relative_path AS album_relative_path
 FROM findings x
 LEFT JOIN current_files f ON f.id=x.file_id
 LEFT JOIN current_albums a ON a.id=x.album_id;
CREATE VIEW v_albums AS -- Counts and technical ranges, not a quality score.
 SELECT a.id, a.library_id, a.relative_path, a.folder, COUNT(f.id) AS file_count,
        AVG(f.duration_seconds) AS average_duration_seconds,
        MIN(f.sample_rate_hz) AS minimum_sample_rate_hz,
        MAX(f.sample_rate_hz) AS maximum_sample_rate_hz
 FROM current_albums a LEFT JOIN current_files f ON f.album_id=a.id
 GROUP BY a.id, a.library_id, a.relative_path, a.folder;
CREATE VIEW library_status AS -- Current library identity and latest full-run status.
 SELECT l.library_uid,l.name,l.current_root,l.profile,l.scope_kind,l.lifecycle_state,l.generation,
        r.run_id AS latest_full_run_id,r.status AS latest_full_run_status,r.committed_utc AS latest_full_run_utc,
        r.album_count,r.file_count
 FROM libraries l
 LEFT JOIN catalog_runs r ON r.run_id=(
   SELECT run_id FROM catalog_runs WHERE library_id=l.id AND scope_kind='full'
   ORDER BY started_utc DESC,run_id DESC LIMIT 1
 );
)sql");

    addSchemaDocs(db);
    addEnumDocs(db);
    auto meta = prepare(db, "INSERT OR REPLACE INTO catalog_meta(key,value) VALUES (?,?);");
    const std::array<std::pair<std::string, std::string>, 4> metadata{{
        {"schema_version", "3"},
        {"created_utc", utcNow()},
        {"sqlite_version", sqlite3_libversion()},
        {"ai_guide",
            "Start with current_albums/current_files for current catalog state; raw tables retain soft-removed history. "
            "Libraries have stable library_uid values independent of name and root. File identity is (library_id, relative_path). "
            "Tags are embedded claims; measurements are separately method-labelled. NULL means unknown or not computed, "
            "while decode_support/analysis_status='not_run' is not a clean result. Use raw_tags for source-scoped values "
            "and record_json for the complete media record. Example: SELECT relative_path FROM v_tracks "
            "WHERE sample_rate_hz BETWEEN 88000 AND 96000; "
            "SELECT relative_path,code,evidence FROM v_findings WHERE severity='warning';"}
    }};
    for (const auto& [key, value] : metadata) {
        bindText(db, meta.handle, 1, key);
        bindText(db, meta.handle, 2, value);
        stepDone(db, meta.handle, "Writing catalog metadata");
    }
}

void requireUnchangedRoot(const fs::path& previous, const fs::path& current)
{
    if (!samePath(previous, current)) {
        throw std::runtime_error("Catalog root changed from '" + pathUtf8(previous) + "' to '" +
            pathUtf8(current) + "'. Use Manage catalogs to relink it, or assign a new library ID.");
    }
}

void recordLibraryRoot(sqlite3* db, sqlite3_int64 libraryId, const std::string& root, const std::string& now)
{
    auto history = prepare(db, R"sql(
INSERT INTO library_roots(library_id,root,first_used_utc,last_used_utc)
VALUES(?,?,?,?)
ON CONFLICT(library_id,root) DO UPDATE SET last_used_utc=excluded.last_used_utc;
)sql");
    checkSqlite(sqlite3_bind_int64(history.handle, 1, libraryId), db, "Binding library id");
    bindText(db, history.handle, 2, root);
    bindText(db, history.handle, 3, now);
    bindText(db, history.handle, 4, now);
    stepDone(db, history.handle, "Recording catalog library root");
}

std::int64_t getLibraryId(sqlite3* db, const CatalogLibraryOptions& options,
    const std::string& root, const std::string& now)
{
    {
        const auto current = CommonUtils::path_from_utf8(root);
        auto otherRoots = prepare(db, "SELECT current_root FROM libraries WHERE library_uid<>?;");
        bindText(db, otherRoots.handle, 1, options.libraryUid);
        for (int result; (result = sqlite3_step(otherRoots.handle)) != SQLITE_DONE;) {
            if (result != SQLITE_ROW) checkSqlite(result, db, "Checking registered library roots");
            const auto* path = reinterpret_cast<const char*>(sqlite3_column_text(otherRoots.handle, 0));
            if (!path || !*path) throw std::runtime_error("A registered catalog has no source root.");
            const auto other = fs::weakly_canonical(CommonUtils::path_from_utf8(path));
            if (isSameOrChildPath(other, current) || isSameOrChildPath(current, other)) {
                throw std::runtime_error("Source root overlaps a registered catalog: '" + std::string(path) + "'.");
            }
        }
    }
    {
        auto existing = prepare(db, "SELECT current_root,generation FROM libraries WHERE library_uid=?;");
        bindText(db, existing.handle, 1, options.libraryUid);
        const int result = sqlite3_step(existing.handle);
        std::uint64_t generation = 0;
        if (result == SQLITE_ROW) {
            requireUnchangedRoot(CommonUtils::path_from_utf8(
                reinterpret_cast<const char*>(sqlite3_column_text(existing.handle, 0))),
                CommonUtils::path_from_utf8(root));
            generation = static_cast<std::uint64_t>(sqlite3_column_int64(existing.handle, 1));
        }
        else if (result != SQLITE_DONE) checkSqlite(result, db, "Checking committed library root");
        if (options.expectedGeneration && generation != *options.expectedGeneration) {
            throw std::runtime_error("The catalog changed since this scan or preview began. Start a new catalog run.");
        }
    }
    auto insert = prepare(db, R"sql(
INSERT INTO libraries(library_uid,name,current_root,profile,scope_kind,created_utc,updated_utc)
VALUES(?,?,?,?,?,?,?)
ON CONFLICT(library_uid) DO UPDATE SET
 name=excluded.name,profile=CASE WHEN ?8 THEN libraries.profile ELSE excluded.profile END,
 scope_kind=excluded.scope_kind,lifecycle_state='active',updated_utc=excluded.updated_utc;
)sql");
    bindText(db, insert.handle, 1, options.libraryUid);
    bindText(db, insert.handle, 2, options.name);
    bindText(db, insert.handle, 3, root);
    bindText(db, insert.handle, 4, options.profile);
    bindText(db, insert.handle, 5, "full");
    bindText(db, insert.handle, 6, now);
    bindText(db, insert.handle, 7, now);
    checkSqlite(sqlite3_bind_int(insert.handle, 8, !options.excludedFolders.empty()), db, "Binding run scope");
    stepDone(db, insert.handle, "Registering catalog library");
    auto query = prepare(db, "SELECT id FROM libraries WHERE library_uid=?;");
    bindText(db, query.handle, 1, options.libraryUid);
    if (sqlite3_step(query.handle) != SQLITE_ROW) {
        throw std::runtime_error("Could not retrieve catalog library id.");
    }
    const auto libraryId = sqlite3_column_int64(query.handle, 0);
    recordLibraryRoot(db, libraryId, root, now);
    return libraryId;
}

std::int64_t getAlbumId(sqlite3* db, std::int64_t libraryId,
    const std::string& relativePath, const std::string& absolutePath,
    const std::string& folder, const std::string& runId)
{
    auto insert = prepare(db, R"sql(
INSERT INTO albums(library_id,relative_path,album_path,folder,first_seen_run,last_seen_run)
VALUES(?,?,?,?,?,?)
ON CONFLICT(library_id,relative_path) DO UPDATE SET
 album_path=excluded.album_path,folder=excluded.folder,last_seen_run=excluded.last_seen_run,
 removed_run=NULL,removed_reason=NULL,excluded_by_config=0;
)sql");
    checkSqlite(sqlite3_bind_int64(insert.handle, 1, libraryId), db, "Binding library id");
    bindText(db, insert.handle, 2, relativePath);
    bindText(db, insert.handle, 3, absolutePath);
    bindText(db, insert.handle, 4, folder);
    bindText(db, insert.handle, 5, runId);
    bindText(db, insert.handle, 6, runId);
    stepDone(db, insert.handle, "Upserting catalog album");
    auto query = prepare(db, "SELECT id FROM albums WHERE library_id=? AND relative_path=?;");
    checkSqlite(sqlite3_bind_int64(query.handle, 1, libraryId), db, "Binding library id");
    bindText(db, query.handle, 2, relativePath);
    if (sqlite3_step(query.handle) != SQLITE_ROW) {
        throw std::runtime_error("Could not retrieve catalog album id.");
    }
    return sqlite3_column_int64(query.handle, 0);
}

std::int64_t findFileId(sqlite3* db, std::int64_t libraryId, const std::string& path)
{
    auto query = prepare(db,
        "SELECT id FROM files WHERE library_id=? AND relative_path=?;");
    checkSqlite(sqlite3_bind_int64(query.handle, 1, libraryId), db, "Binding library id");
    bindText(db, query.handle, 2, path);
    const int result = sqlite3_step(query.handle);
    if (result == SQLITE_DONE) return 0;
    if (result != SQLITE_ROW) checkSqlite(result, db, "Finding catalog file");
    return sqlite3_column_int64(query.handle, 0);
}

void insertRecord(sqlite3* db, std::int64_t libraryId, std::int64_t albumId,
    const std::string& relativePath, const MediaRecord& record,
    const std::string& recordJson, const std::string& runId, const std::string& scannedUtc)
{
    auto upsert = prepare(db, R"sql(
INSERT INTO files(
 library_id,album_id,relative_path,format,size_bytes,modified_utc,duration_seconds,bit_rate_kbps,
 sample_rate_hz,channels,declared_bits_per_sample,total_samples,flac_md5,tag_vendor,support_tags,
 native_inventory_support,decode_support,chapter_support,analysis_status,scan_tier,sha256,pcm_hash,scanned_utc,
 first_seen_run,last_seen_run,removed_run,removed_reason,excluded_by_config,record_json)
VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)
ON CONFLICT(library_id,relative_path) DO UPDATE SET
 album_id=excluded.album_id,format=excluded.format,size_bytes=excluded.size_bytes,
 modified_utc=excluded.modified_utc,duration_seconds=excluded.duration_seconds,
 bit_rate_kbps=excluded.bit_rate_kbps,sample_rate_hz=excluded.sample_rate_hz,
 channels=excluded.channels,declared_bits_per_sample=excluded.declared_bits_per_sample,
 total_samples=excluded.total_samples,flac_md5=excluded.flac_md5,tag_vendor=excluded.tag_vendor,
 support_tags=excluded.support_tags,native_inventory_support=excluded.native_inventory_support,
 decode_support=excluded.decode_support,chapter_support=excluded.chapter_support,
 analysis_status=excluded.analysis_status,scan_tier=excluded.scan_tier,
 sha256=excluded.sha256,pcm_hash=excluded.pcm_hash,scanned_utc=excluded.scanned_utc,
 last_seen_run=excluded.last_seen_run,removed_run=NULL,removed_reason=NULL,
 excluded_by_config=0,record_json=excluded.record_json;
)sql");
    checkSqlite(sqlite3_bind_int64(upsert.handle, 1, libraryId), db, "Binding library id");
    checkSqlite(sqlite3_bind_int64(upsert.handle, 2, albumId), db, "Binding album id");
    bindText(db, upsert.handle, 3, relativePath);
    bindText(db, upsert.handle, 4, record.format);
    checkSqlite(sqlite3_bind_int64(upsert.handle, 5,
        static_cast<sqlite3_int64>(record.sizeBytes)), db, "Binding file size");
    bindOptionalText(db, upsert.handle, 6, record.modifiedUtc);
    bindOptionalDouble(db, upsert.handle, 7, record.durationSeconds);
    bindOptionalInteger(db, upsert.handle, 8, record.bitRateKbps);
    bindOptionalInteger(db, upsert.handle, 9, record.sampleRateHz);
    bindOptionalInteger(db, upsert.handle, 10, record.channels);
    bindOptionalInteger(db, upsert.handle, 11, record.declaredBitsPerSample);
    bindOptionalInteger(db, upsert.handle, 12, record.totalSamples);
    bindOptionalText(db, upsert.handle, 13, record.flacMd5);
    bindOptionalText(db, upsert.handle, 14, record.tagVendor);
    bindText(db, upsert.handle, 15, record.tagSupport);
    bindText(db, upsert.handle, 16, record.nativeInventorySupport);
    bindText(db, upsert.handle, 17, record.decodeSupport);
    bindText(db, upsert.handle, 18, record.chapterSupport);
    bindText(db, upsert.handle, 19, record.analysisStatus);
    bindText(db, upsert.handle, 20, record.scanTier);
    bindOptionalText(db, upsert.handle, 21, record.integrity.fileSha256);
    bindOptionalText(db, upsert.handle, 22, record.integrity.pcmSha256);
    bindText(db, upsert.handle, 23, scannedUtc);
    bindText(db, upsert.handle, 24, runId);
    bindText(db, upsert.handle, 25, runId);
    checkSqlite(sqlite3_bind_null(upsert.handle, 26), db, "Binding NULL removed run");
    checkSqlite(sqlite3_bind_null(upsert.handle, 27), db, "Binding NULL removal reason");
    checkSqlite(sqlite3_bind_int(upsert.handle, 28, 0), db, "Binding catalog exclusion state");
    bindText(db, upsert.handle, 29, recordJson);
    stepDone(db, upsert.handle, "Upserting catalog file");

    const std::int64_t fileId = findFileId(db, libraryId, relativePath);
    if (fileId == 0) throw std::runtime_error("Could not retrieve catalog file id.");
    const std::array childTables{
        "tags", "raw_tags", "pictures", "chapters", "measurements", "findings"
    };
    for (const char* table : childTables) {
        const std::string sql = std::string("DELETE FROM ") + table + " WHERE file_id=?;";
        auto remove = prepare(db, sql.c_str());
        checkSqlite(sqlite3_bind_int64(remove.handle, 1, fileId), db, "Binding file id");
        stepDone(db, remove.handle, "Replacing catalog child rows");
    }

    auto tag = prepare(db,
        "INSERT INTO tags(file_id,field,value,ordinal) VALUES(?,?,?,?);");
    for (const auto& [field, values] : record.tags) {
        for (std::size_t ordinal = 0; ordinal < values.size(); ++ordinal) {
            checkSqlite(sqlite3_bind_int64(tag.handle, 1, fileId), db, "Binding file id");
            bindText(db, tag.handle, 2, field);
            bindText(db, tag.handle, 3, values[ordinal]);
            checkSqlite(sqlite3_bind_int64(tag.handle, 4, static_cast<sqlite3_int64>(ordinal)),
                db, "Binding tag ordinal");
            stepDone(db, tag.handle, "Inserting normalized tag");
        }
    }

    auto raw = prepare(db, R"sql(
INSERT INTO raw_tags(file_id,ordinal,scope,key,value,frame,description,language,encoding)
VALUES(?,?,?,?,?,?,?,?,?);
)sql");
    for (const auto& item : record.rawTags) {
        checkSqlite(sqlite3_bind_int64(raw.handle, 1, fileId), db, "Binding file id");
        checkSqlite(sqlite3_bind_int64(raw.handle, 2, item.ordinal), db, "Binding raw tag ordinal");
        bindText(db, raw.handle, 3, item.scope);
        bindText(db, raw.handle, 4, item.key);
        bindText(db, raw.handle, 5, item.value);
        bindOptionalText(db, raw.handle, 6, item.frame);
        bindOptionalText(db, raw.handle, 7, item.description);
        bindOptionalText(db, raw.handle, 8, item.language);
        bindOptionalInteger(db, raw.handle, 9, item.encoding);
        stepDone(db, raw.handle, "Inserting raw tag");
    }

    auto picture = prepare(db, R"sql(
INSERT INTO pictures(file_id,ordinal,picture_type,mime,description,width,height,size_bytes,sha256)
VALUES(?,?,?,?,?,?,?,?,?);
)sql");
    for (std::size_t ordinal = 0; ordinal < record.pictures.size(); ++ordinal) {
        const auto& item = record.pictures[ordinal];
        checkSqlite(sqlite3_bind_int64(picture.handle, 1, fileId), db, "Binding file id");
        checkSqlite(sqlite3_bind_int64(picture.handle, 2, static_cast<sqlite3_int64>(ordinal)),
            db, "Binding picture ordinal");
        bindOptionalInteger(db, picture.handle, 3, item.type);
        bindOptionalText(db, picture.handle, 4, item.mime);
        bindOptionalText(db, picture.handle, 5, item.description);
        bindOptionalInteger(db, picture.handle, 6, item.width);
        bindOptionalInteger(db, picture.handle, 7, item.height);
        checkSqlite(sqlite3_bind_int64(picture.handle, 8,
            static_cast<sqlite3_int64>(item.sizeBytes)), db, "Binding picture size");
        bindOptionalText(db, picture.handle, 9, item.sha256);
        stepDone(db, picture.handle, "Inserting picture descriptor");
    }

    auto chapter = prepare(db, R"sql(
INSERT INTO chapters(file_id,ordinal,chapter_id,time_base,start_tick,start_seconds,end_tick,end_seconds)
VALUES(?,?,?,?,?,?,?,?);
)sql");
    auto chapterTag = prepare(db, R"sql(
INSERT INTO chapter_tags(file_id,chapter_ordinal,field,value,ordinal) VALUES(?,?,?,?,?);
)sql");
    for (std::size_t ordinal = 0; ordinal < record.chapters.size(); ++ordinal) {
        const auto& item = record.chapters[ordinal];
        checkSqlite(sqlite3_bind_int64(chapter.handle, 1, fileId), db, "Binding file id");
        checkSqlite(sqlite3_bind_int64(chapter.handle, 2, static_cast<sqlite3_int64>(ordinal)),
            db, "Binding chapter ordinal");
        bindOptionalInteger(db, chapter.handle, 3, item.id);
        bindOptionalText(db, chapter.handle, 4, item.timeBase);
        bindOptionalInteger(db, chapter.handle, 5, item.start);
        bindOptionalDouble(db, chapter.handle, 6, item.startSeconds);
        bindOptionalInteger(db, chapter.handle, 7, item.end);
        bindOptionalDouble(db, chapter.handle, 8, item.endSeconds);
        stepDone(db, chapter.handle, "Inserting chapter");
        for (const auto& [field, values] : item.tags) {
            for (std::size_t tagOrdinal = 0; tagOrdinal < values.size(); ++tagOrdinal) {
                checkSqlite(sqlite3_bind_int64(chapterTag.handle, 1, fileId), db,
                    "Binding file id");
                checkSqlite(sqlite3_bind_int64(chapterTag.handle, 2,
                    static_cast<sqlite3_int64>(ordinal)), db, "Binding chapter ordinal");
                bindText(db, chapterTag.handle, 3, field);
                bindText(db, chapterTag.handle, 4, values[tagOrdinal]);
                checkSqlite(sqlite3_bind_int64(chapterTag.handle, 5,
                    static_cast<sqlite3_int64>(tagOrdinal)), db, "Binding chapter tag ordinal");
                stepDone(db, chapterTag.handle, "Inserting chapter tag");
            }
        }
    }

    auto measurement = prepare(db,
        "INSERT INTO measurements(file_id,kind,status,json) VALUES(?,?,?,?);");
    for (const auto& [kind, status] : std::array{
        std::pair{"integrity", record.integrity.status},
        std::pair{"audioAnalysis", record.analysisStatus}
    }) {
        checkSqlite(sqlite3_bind_int64(measurement.handle, 1, fileId), db, "Binding file id");
        bindText(db, measurement.handle, 2, kind);
        bindText(db, measurement.handle, 3, status);
        bindText(db, measurement.handle, 4, objectJson(recordJson, kind));
        stepDone(db, measurement.handle, "Inserting catalog measurement");
    }

    auto finding = prepare(db,
        "INSERT INTO findings(file_id,album_id,code,severity,confidence,evidence) VALUES(?,NULL,?,?,?,?);");
    for (const auto& item : record.findings) {
        checkSqlite(sqlite3_bind_int64(finding.handle, 1, fileId), db, "Binding file id");
        bindText(db, finding.handle, 2, item.code);
        bindText(db, finding.handle, 3, item.severity);
        bindText(db, finding.handle, 4, item.confidence);
        bindText(db, finding.handle, 5, item.evidence);
        stepDone(db, finding.handle, "Inserting catalog finding");
    }
}

bool hasCatalogVersion(sqlite3* db)
{
    const auto version = pragmaInteger(db, "PRAGMA user_version;");
    return version == 3 || version == 4;
}

void upgradeScopedRuns(sqlite3* db)
{
    if (pragmaInteger(db, "PRAGMA user_version;") == 4) return;
    execute(db, R"sql(
CREATE TABLE catalog_runs_v4 (
 run_id TEXT PRIMARY KEY,
 library_id INTEGER NOT NULL REFERENCES libraries(id) ON DELETE CASCADE,
 profile TEXT NOT NULL,
 scope_kind TEXT NOT NULL CHECK(scope_kind IN ('full','partial')),
 status TEXT NOT NULL CHECK(status IN ('running','committed')),
 extraction_fingerprint TEXT NOT NULL,
 started_utc TEXT NOT NULL,
 committed_utc TEXT,
 album_count INTEGER NOT NULL DEFAULT 0,
 file_count INTEGER NOT NULL DEFAULT 0,
 excluded_folders TEXT CHECK((scope_kind='full')=(excluded_folders IS NULL))
);
INSERT INTO catalog_runs_v4(run_id,library_id,profile,scope_kind,status,extraction_fingerprint,
    started_utc,committed_utc,album_count,file_count)
SELECT run_id,library_id,profile,scope_kind,status,extraction_fingerprint,
    started_utc,committed_utc,album_count,file_count FROM catalog_runs ORDER BY rowid;
DROP VIEW library_status;
DROP TABLE catalog_runs;
ALTER TABLE catalog_runs_v4 RENAME TO catalog_runs;
CREATE VIEW library_status AS
 SELECT l.library_uid,l.name,l.current_root,l.profile,l.scope_kind,l.lifecycle_state,l.generation,
        r.run_id AS latest_full_run_id,r.status AS latest_full_run_status,r.committed_utc AS latest_full_run_utc,
        r.album_count,r.file_count
 FROM libraries l
 LEFT JOIN catalog_runs r ON r.run_id=(
   SELECT run_id FROM catalog_runs WHERE library_id=l.id AND scope_kind='full'
   ORDER BY started_utc DESC,run_id DESC LIMIT 1
 );
UPDATE catalog_meta SET value='4' WHERE key='schema_version';
PRAGMA user_version=4;
)sql");
    addSchemaDocs(db);
    addEnumDocs(db);
}

void validateSchema(sqlite3* db)
{
    const auto version = pragmaInteger(db, "PRAGMA user_version;");
    if (version == 2) {
        throw std::runtime_error("Refusing a schema-v2 catalog; prototype databases are not migrated or imported.");
    }
    if (version == 3 || version == 4) {
        static constexpr std::array requiredTables{
            "libraries", "library_roots", "catalog_runs", "albums", "files", "tags",
            "raw_tags", "pictures", "chapters", "chapter_tags", "measurements", "findings",
            "schema_docs", "enum_docs", "catalog_meta"
        };
        static constexpr std::array requiredViews{
            "current_albums", "current_files", "v_tracks", "v_findings", "v_albums", "library_status"
        };
        for (const char* table : requiredTables) {
            if (!hasObject(db, "table", table)) {
                throw std::runtime_error(std::string("The schema-v3 catalog is missing table '") + table + "'.");
            }
        }
        for (const char* view : requiredViews) {
            if (!hasObject(db, "view", view)) {
                throw std::runtime_error(std::string("The schema-v3 catalog is missing view '") + view + "'.");
            }
        }
        if (pragmaInteger(db, "SELECT COUNT(*) FROM pragma_table_info('pictures') WHERE name='sha256';") != 1 ||
            pragmaInteger(db, "SELECT COUNT(*) FROM pragma_table_info('catalog_runs') WHERE name='extraction_fingerprint';") != 1 ||
            (version == 4 && pragmaInteger(db,
                "SELECT COUNT(*) FROM pragma_table_info('catalog_runs') WHERE name='excluded_folders';") != 1)) {
            throw std::runtime_error("Refusing a catalog without the required publication columns.");
        }
        return;
    }
    if (version != 0) {
        throw std::runtime_error("Refusing a database with an unsupported SQLite user_version.");
    }
    const auto userTables = pragmaInteger(db,
        "SELECT COUNT(*) FROM sqlite_schema WHERE type='table' AND name NOT LIKE 'sqlite_%';");
    if (userTables != 0) {
        throw std::runtime_error(
            "Refusing an existing database without catalog schema v3; it was not modified.");
    }
    execute(db, "BEGIN IMMEDIATE;");
    try {
        createSchema(db);
        execute(db, "PRAGMA user_version=3;");
        execute(db, "COMMIT;");
    }
    catch (...) {
        sqlite3_exec(db, "ROLLBACK;", nullptr, nullptr, nullptr);
        throw;
    }
}

bool isSafeRelative(const std::filesystem::path& path)
{
    if (path.empty() || path == "." || path.is_absolute() || path.has_root_name()) return false;
    for (const auto& component : path) {
        if (component == "..") return false;
    }
    return true;
}

fs::path requireReachableLibraryRoot(const fs::path& libraryRoot)
{
    std::error_code ec;
    const auto canonicalRoot = fs::canonical(libraryRoot, ec);
    if (ec || !fs::is_directory(canonicalRoot)) {
        throw std::runtime_error("The complete library root is not an accessible directory.");
    }
    fs::directory_iterator entry(canonicalRoot, ec);
    if (ec) {
        throw std::runtime_error("The complete library root cannot be listed: " + ec.message());
    }
    const fs::directory_iterator end;
    while (entry != end) {
        entry.increment(ec);
        if (ec) {
            throw std::runtime_error("The complete library root cannot be listed: " + ec.message());
        }
    }
    return canonicalRoot;
}

using CatalogRecordIndex = std::map<std::string, const MediaRecord*>;

CatalogRecordIndex indexInputRecords(const DirectoryContentEntryList& albums,
    const fs::path& canonicalLibraryRoot, const SourceFolderScope::Folders& excludedFolders)
{
    std::set<std::string> seenAlbums;
    CatalogRecordIndex seenFiles;
    std::error_code ec;
    for (const auto& album : albums) {
        if (album.fragmentIndex || album.fragmentCount || album.fragmentSet) {
            throw std::runtime_error("Catalog publication requires complete reassembled albums.");
        }
        const auto canonicalAlbumPath = fs::weakly_canonical(album.path.path(), ec);
        const bool rootAlbum = !ec && samePath(canonicalAlbumPath, canonicalLibraryRoot);
        if (ec || (!rootAlbum && !isSameOrChildPath(canonicalAlbumPath, canonicalLibraryRoot))) {
            throw std::runtime_error("An album is outside the configured library root.");
        }
        const auto albumRelative = rootAlbum ? fs::path(".") :
            canonicalAlbumPath.lexically_relative(canonicalLibraryRoot);
        if (albumRelative != "." && !isSafeRelative(albumRelative)) {
            throw std::runtime_error("An album path is not a safe library-relative path.");
        }
        if (SourceFolderScope::Excludes(excludedFolders, albumRelative)) {
            throw std::runtime_error("Catalog publication contains an excluded album.");
        }
        if (!seenAlbums.insert(pathString(albumRelative)).second) {
            throw std::runtime_error("The complete catalog input contains a duplicate album path.");
        }
        for (const auto& track : album.trackList) {
            if (!track.catalogRecord) {
                throw std::runtime_error(
                    "Catalog publication requires a complete extracted media record for every track.");
            }
            if (track.libraryRoot) {
                const auto trackRoot = fs::weakly_canonical(*track.libraryRoot, ec);
                if (ec || !samePath(trackRoot, canonicalLibraryRoot)) {
                    throw std::runtime_error("An extracted track belongs to a different library root.");
                }
            }
            const auto fileRelative = (albumRelative /
                CommonUtils::path_from_utf8(track.catalogRecord->relativePath)).lexically_normal();
            if (track.catalogRecord->relativePath.empty() || !isSafeRelative(fileRelative) ||
                fileRelative == albumRelative || SourceFolderScope::Excludes(excludedFolders, fileRelative)) {
                throw std::runtime_error("A catalog file path is not a safe library-relative path.");
            }
            if (!seenFiles.emplace(pathString(fileRelative), &*track.catalogRecord).second) {
                throw std::runtime_error("The complete catalog input contains a duplicate file path.");
            }
        }
    }
    return seenFiles;
}

struct CatalogReconciliation
{
    CatalogRemovalPreview preview;
    std::vector<std::pair<std::string, bool>> unseenFiles;
};

struct IndexedFailure
{
    std::string albumRelative;
    const CatalogFileFailure* failure{ nullptr };
};
using CatalogFailureIndex = std::map<std::string, IndexedFailure>;

// Failed tracks are identified like snapshot records (library-relative, '/' separated) and must not overlap them.
CatalogFailureIndex indexFailures(const std::vector<CatalogFileFailure>& failures,
    const fs::path& canonicalLibraryRoot, const SourceFolderScope::Folders& excludedFolders,
    const CatalogRecordIndex& inputFilePaths)
{
    CatalogFailureIndex index;
    std::error_code ec;
    for (const auto& failure : failures) {
        const auto canonical = fs::weakly_canonical(failure.path, ec);
        if (ec || !isSameOrChildPath(canonical, canonicalLibraryRoot) || samePath(canonical, canonicalLibraryRoot)) {
            throw std::runtime_error("A failed catalog track is outside the configured library root.");
        }
        const auto relative = canonical.lexically_relative(canonicalLibraryRoot);
        if (!isSafeRelative(relative) || SourceFolderScope::Excludes(excludedFolders, relative)) {
            throw std::runtime_error("A failed catalog track is not a safe in-scope library-relative path.");
        }
        auto key = pathString(relative);
        if (inputFilePaths.contains(key)) {
            throw std::runtime_error("A catalog track cannot be both published and recorded as failed.");
        }
        auto albumRelative = relative.parent_path();
        if (!failure.album.empty()) {
            const auto album = fs::weakly_canonical(failure.album, ec);
            if (ec || !(samePath(album, canonicalLibraryRoot) || isSameOrChildPath(album, canonicalLibraryRoot)) ||
                !isSameOrChildPath(canonical, album)) {
                throw std::runtime_error("A failed catalog track is outside its album.");
            }
            albumRelative = samePath(album, canonicalLibraryRoot) ? fs::path() :
                album.lexically_relative(canonicalLibraryRoot);
        }
        index.emplace(std::move(key), IndexedFailure{
            albumRelative.empty() ? std::string(".") : pathString(albumRelative), &failure });
    }
    return index;
}

constexpr const char* catalogFailuresSchema = R"sql(
CREATE TABLE IF NOT EXISTS catalog_failures ( -- Tracks that could not be extracted by the latest run covering them.
 library_id INTEGER NOT NULL REFERENCES libraries(id) ON DELETE CASCADE, -- Owning library.
 relative_path TEXT NOT NULL, -- Library-relative track path, '/' separated.
 album_path TEXT NOT NULL, -- Library-relative album path; '.' for the library root.
 run_id TEXT NOT NULL, -- Latest committed run that recorded the failure.
 stage TEXT NOT NULL, -- Processing stage that failed.
 code TEXT NOT NULL, -- Stable failure code.
 message TEXT NOT NULL, -- Human-readable failure reason.
 first_failed_utc TEXT NOT NULL, -- First run time in UTC that recorded this failure.
 last_failed_utc TEXT NOT NULL, -- Latest run time in UTC that recorded this failure.
 attempts INTEGER NOT NULL DEFAULT 1, -- Committed runs that recorded this failure.
 PRIMARY KEY(library_id, relative_path)
);
)sql";

bool tableExists(sqlite3* db, const char* table)
{
    return hasObject(db, "table", table);
}

// Replaces this library's recorded failures inside the publication scope with the run's failures.
void recordCatalogFailures(sqlite3* db, std::int64_t libraryId, const CatalogFailureIndex& failures,
    const SourceFolderScope::Folders& excludedFolders, std::string_view runId, std::string_view nowUtc)
{
    if (failures.empty() && !tableExists(db, "catalog_failures")) return;
    execute(db, catalogFailuresSchema);
    std::vector<std::string> inScope;
    {
        auto existing = prepare(db, "SELECT relative_path FROM catalog_failures WHERE library_id=?;");
        checkSqlite(sqlite3_bind_int64(existing.handle, 1, libraryId), db, "Binding library id");
        int step;
        while ((step = sqlite3_step(existing.handle)) == SQLITE_ROW) {
            const auto* text = reinterpret_cast<const char*>(sqlite3_column_text(existing.handle, 0));
            const std::string path = text ? text : "";
            if (!failures.contains(path) &&
                !SourceFolderScope::Excludes(excludedFolders, CommonUtils::path_from_utf8(path))) {
                inScope.push_back(path);
            }
        }
        if (step != SQLITE_DONE) checkSqlite(step, db, "Reading recorded catalog failures");
    }
    auto remove = prepare(db, "DELETE FROM catalog_failures WHERE library_id=? AND relative_path=?;");
    for (const auto& path : inScope) {
        checkSqlite(sqlite3_bind_int64(remove.handle, 1, libraryId), db, "Binding library id");
        bindText(db, remove.handle, 2, path);
        stepDone(db, remove.handle, "Clearing a resolved catalog failure");
        checkSqlite(sqlite3_reset(remove.handle), db, "Resetting catalog failure removal");
    }
    auto upsert = prepare(db, R"sql(
INSERT INTO catalog_failures(library_id,relative_path,album_path,run_id,stage,code,message,
                             first_failed_utc,last_failed_utc,attempts)
VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?8,1)
ON CONFLICT(library_id,relative_path) DO UPDATE SET album_path=excluded.album_path,run_id=excluded.run_id,
 stage=excluded.stage,code=excluded.code,message=excluded.message,last_failed_utc=excluded.last_failed_utc,
 attempts=catalog_failures.attempts+1;
)sql");
    for (const auto& [path, failure] : failures) {
        checkSqlite(sqlite3_bind_int64(upsert.handle, 1, libraryId), db, "Binding library id");
        bindText(db, upsert.handle, 2, path);
        bindText(db, upsert.handle, 3, failure.albumRelative);
        bindText(db, upsert.handle, 4, runId);
        bindText(db, upsert.handle, 5, failure.failure->stage.empty() ? "metadata" : failure.failure->stage);
        bindText(db, upsert.handle, 6, failure.failure->code.empty() ? "extraction-failed" : failure.failure->code);
        bindText(db, upsert.handle, 7, failure.failure->message);
        bindText(db, upsert.handle, 8, nowUtc);
        stepDone(db, upsert.handle, "Recording a catalog failure");
        checkSqlite(sqlite3_reset(upsert.handle), db, "Resetting catalog failure record");
    }
}

CatalogReconciliation measureRemovals(sqlite3* database, sqlite3_int64 libraryId,
    const CatalogRecordIndex& inputFilePaths, const fs::path& root,
    const SourceFolderScope::Folders& excludedFolders, const CatalogFailureIndex& failedFiles = {})
{
    CatalogReconciliation reconciliation;
    auto query = prepare(database,
        "SELECT relative_path, excluded_by_config FROM files WHERE library_id=? AND removed_run IS NULL;");
    checkSqlite(sqlite3_bind_int64(query.handle, 1, libraryId), database,
        "Binding library id for reconciliation preview");
    for (;;) {
        const int result = sqlite3_step(query.handle);
        if (result == SQLITE_DONE) break;
        if (result != SQLITE_ROW) {
            checkSqlite(result, database, "Reading current catalog files for reconciliation");
        }
        const auto* path = sqlite3_column_text(query.handle, 0);
        if (path == nullptr) {
            throw std::runtime_error("The catalog contains a current file without a relative path.");
        }
        const auto* file = reinterpret_cast<const char*>(path);
        const auto relative = CommonUtils::path_from_utf8(file);
        if (SourceFolderScope::Excludes(excludedFolders, relative)) continue;
        const bool wasIncluded = sqlite3_column_int(query.handle, 1) == 0;
        if (wasIncluded) ++reconciliation.preview.presentFiles;
        // A failed track keeps its previous record; it is neither removed nor excluded by this run.
        if (inputFilePaths.contains(file) || failedFiles.contains(file)) continue;
        if (!isSafeRelative(relative)) {
            throw std::runtime_error("Unsafe file path in catalog reconciliation.");
        }
        auto current = root;
        bool absent = false;
        for (const auto& part : relative) {
            current /= part;
            std::error_code error;
            const auto status = fs::symlink_status(current, error);
            if (error == std::errc::no_such_file_or_directory ||
                (!error && status.type() == fs::file_type::not_found)) {
                absent = true;
                break;
            }
            if (error || PlatformUtils::IsLinkOrReparsePoint(current)) {
                throw std::runtime_error("Cannot verify catalog removal for '" + pathUtf8(current) + "'.");
            }
            if (!fs::is_directory(status)) break;
        }
        reconciliation.unseenFiles.emplace_back(file, absent);
        if (absent) {
            if (!wasIncluded) ++reconciliation.preview.presentFiles;
            ++reconciliation.preview.filesToRemove;
        }
    }
    return reconciliation;
}

}

bool CatalogDatabase::Import(const DirectoryContentEntryList& albums,
    const CatalogLibraryOptions& library, const std::filesystem::path& databasePath,
    bool allowMassRemoval, CatalogImportResult* result)
{
    try {
        if (result) *result = {};
        const bool partial = !library.excludedFolders.empty();
        if (library.libraryUid.empty() || library.name.empty() ||
            library.currentRoot.empty() || library.profile.empty() || library.scope != (partial ? "partial" : "full")) {
            throw std::runtime_error("A stable library UID, name, root, profile and consistent scope are required.");
        }

        const auto canonicalLibraryRoot = requireReachableLibraryRoot(library.currentRoot);
        const auto inputFilePaths = indexInputRecords(albums, canonicalLibraryRoot, library.excludedFolders);
        const auto failedFiles = indexFailures(library.failures, canonicalLibraryRoot, library.excludedFolders,
            inputFilePaths);
        rapidjson::StringBuffer scopeBuffer;
        rapidjson::Writer<rapidjson::StringBuffer> scopeWriter(scopeBuffer);
        scopeWriter.StartArray();
        for (const auto& folder : library.excludedFolders) {
            const auto value = pathString(folder);
            scopeWriter.String(value.data(), static_cast<rapidjson::SizeType>(value.size()));
        }
        scopeWriter.EndArray();
        std::error_code ec;

        const auto absoluteDatabase = fs::absolute(databasePath, ec).lexically_normal();
        if (ec || absoluteDatabase.filename().empty()) {
            throw std::runtime_error("Cannot resolve database destination: " +
                (ec ? ec.message() : std::string("missing file name")));
        }
        const auto canonicalDatabase = fs::weakly_canonical(absoluteDatabase, ec);
        if (ec) throw std::runtime_error("Cannot resolve database destination: " + ec.message());
        if (isSameOrChildPath(canonicalDatabase, canonicalLibraryRoot)) {
            throw std::runtime_error("Database destination must not be inside the source library.");
        }
        std::string storageError;
        if (!PlatformUtils::IsLocalCatalogStorage(absoluteDatabase,
                library.storageKind, storageError)) {
            throw std::runtime_error(storageError);
        }

        std::map<std::string, std::uint64_t> approvedReplacements;
        if (!library.replacementCatalogs.empty()) {
            if (library.replacementBackupPath.empty()) {
                throw std::runtime_error("Catalog replacement requires a backup destination.");
            }
            for (const auto& approval : library.replacementCatalogs) {
                if (approval.libraryUid.empty() || approval.libraryUid == library.libraryUid ||
                    !approvedReplacements.emplace(approval.libraryUid, approval.generation).second) {
                    throw std::runtime_error("Catalog replacement approvals contain an invalid or duplicate library ID.");
                }
            }
            const bool committedReplacementReplay = !library.publicationId.empty() &&
                CatalogDatabase::VerifyCommittedRun(
                    absoluteDatabase, library.libraryUid, library.publicationId, library.storageKind);
            std::vector<CatalogLibraryInfo> inventory;
            if (!ListLibraries(absoluteDatabase, inventory, library.storageKind)) {
                throw std::runtime_error("Cannot verify saved catalog roots before replacement.");
            }
            std::map<std::string, std::uint64_t> conflicts;
            for (const auto& saved : inventory) {
                if (saved.libraryUid == library.libraryUid) continue;
                const auto savedRoot = fs::weakly_canonical(saved.currentRoot);
                if (isSameOrChildPath(savedRoot, canonicalLibraryRoot) ||
                    isSameOrChildPath(canonicalLibraryRoot, savedRoot)) {
                    conflicts.emplace(saved.libraryUid, saved.generation);
                }
            }
            if (!committedReplacementReplay && conflicts != approvedReplacements) {
                throw std::runtime_error(
                    "The saved catalog overlap set or generation changed after approval. Refresh inventory and confirm again.");
            }

            std::error_code backupError;
            const auto absoluteBackup = fs::absolute(library.replacementBackupPath, backupError).lexically_normal();
            if (backupError || absoluteBackup.filename().empty()) {
                throw std::runtime_error("Cannot resolve catalog replacement backup destination.");
            }
            const auto canonicalBackup = fs::weakly_canonical(absoluteBackup, backupError);
            if (backupError || isSameOrChildPath(canonicalBackup, canonicalDatabase) ||
                isSameOrChildPath(canonicalDatabase, canonicalBackup) ||
                isSameOrChildPath(canonicalBackup, canonicalLibraryRoot) ||
                isSameOrChildPath(canonicalLibraryRoot, canonicalBackup)) {
                throw std::runtime_error(
                    "Catalog replacement backup must be outside the live database and source library.");
            }
            for (const auto& saved : inventory) {
                const auto savedRoot = fs::weakly_canonical(saved.currentRoot);
                if (isSameOrChildPath(canonicalBackup, savedRoot) ||
                    isSameOrChildPath(savedRoot, canonicalBackup)) {
                    throw std::runtime_error(
                        "Catalog replacement backup must be outside every saved source library.");
                }
            }

            const auto backupStatus = fs::symlink_status(absoluteBackup, backupError);
            const bool backupMissing = backupError == std::errc::no_such_file_or_directory ||
                (!backupError && backupStatus.type() == fs::file_type::not_found);
            if (backupMissing) {
                if (committedReplacementReplay) {
                    throw std::runtime_error(
                        "The catalog replacement is already committed, but its original backup is missing. "
                        "Restore the original backup to the saved path before resuming; "
                        "a backup of the replaced database cannot recover the old collections.");
                }
                backupError.clear();
                if (!Backup(absoluteDatabase, absoluteBackup, library.storageKind)) {
                    throw std::runtime_error("Could not create and validate the catalog replacement backup.");
                }
            } else {
                if (backupError || !fs::is_regular_file(backupStatus) ||
                    PlatformUtils::IsLinkOrReparsePoint(absoluteBackup) ||
                    !Validate(absoluteBackup, "auto")) {
                    throw std::runtime_error(
                        "The existing catalog replacement backup is unsafe or invalid.");
                }
                std::vector<CatalogLibraryInfo> backupInventory;
                if (!ListLibraries(absoluteBackup, backupInventory, "auto")) {
                    throw std::runtime_error("Cannot inspect the existing catalog replacement backup.");
                }
                for (const auto& [libraryUid, generation] : approvedReplacements) {
                    const auto saved = std::ranges::find(backupInventory, libraryUid,
                        &CatalogLibraryInfo::libraryUid);
                    if (saved == backupInventory.end() || saved->generation != generation) {
                        throw std::runtime_error(
                            "The existing backup does not contain the approved saved catalog generations.");
                    }
                }
            }
        } else if (!library.replacementBackupPath.empty()) {
            throw std::runtime_error("A catalog replacement backup path requires explicit replacement approvals.");
        }

        const auto databaseParent = absoluteDatabase.parent_path();
        PlatformUtils::ScopedCurrentDirectory outputDirectory;
        if (!outputDirectory.EnterValidatedDirectory(databaseParent, canonicalLibraryRoot, true)) {
            throw std::runtime_error("Cannot safely enter the database output directory.");
        }
        const auto outputDatabasePath = outputDirectory.ResolvePath(absoluteDatabase.filename());
        if (!outputDirectory.IsAnchored(databaseParent)) {
            throw std::runtime_error("Database output directory changed before import.");
        }

        Database database;
        const auto databasePathUtf8 = pathUtf8(outputDatabasePath);
#ifdef _WIN32
        const int openResult = sqlite3_open_v2(databasePathUtf8.c_str(), &database.handle,
            SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, "win32-longpath");
#else
        const int openResult = sqlite3_open_v2(databasePathUtf8.c_str(), &database.handle,
            SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
#endif
        checkSqlite(openResult, database.handle, "Opening shared catalog database");
        checkSqlite(sqlite3_busy_timeout(database.handle, 5000), database.handle,
            "Setting catalog database busy timeout");
        execute(database.handle, "PRAGMA foreign_keys=ON;");
        validateSchema(database.handle);
        execute(database.handle, "PRAGMA journal_mode=WAL;");
        execute(database.handle, "PRAGMA synchronous=FULL;");

        std::size_t totalTracks = 0;
        for (const auto& album : albums) totalTracks += album.trackList.size();
        RunLogging::PhaseProgress records("Database publication", totalTracks,
            "records processed", "", "database.records");

        execute(database.handle, "BEGIN IMMEDIATE;");
        try {
            if (partial) upgradeScopedRuns(database.handle);
            const auto runId = library.publicationId.empty() ? newScanId() : library.publicationId;
            const auto startedUtc = utcNow();
            const auto libraryRootUtf8 = pathUtf8(canonicalLibraryRoot);
            if (!library.publicationId.empty()) {
                auto previous = prepare(database.handle, R"sql(
SELECT l.library_uid,l.current_root,l.generation,r.profile,r.extraction_fingerprint,r.status,r.scope_kind
FROM catalog_runs r JOIN libraries l ON l.id=r.library_id WHERE r.run_id=?;
)sql");
                bindText(database.handle, previous.handle, 1, runId);
                const int step = sqlite3_step(previous.handle);
                if (step == SQLITE_ROW) {
                    const auto matches = [&](int column, std::string_view expected) {
                        const auto* value = reinterpret_cast<const char*>(sqlite3_column_text(previous.handle, column));
                        return value && expected == value;
                    };
                    if (!library.expectedGeneration ||
                        static_cast<std::uint64_t>(sqlite3_column_int64(previous.handle, 2)) != *library.expectedGeneration + 1 ||
                        !matches(0, library.libraryUid) || !matches(1, libraryRootUtf8) ||
                        !matches(3, library.profile) || !matches(4, library.extractionFingerprint) ||
                        !matches(5, "committed") || !matches(6, library.scope)) {
                        throw std::runtime_error("The existing publication cannot be replayed against this catalog.");
                    }
                    previous = Statement{};
                    if (partial) {
                        auto scope = prepare(database.handle,
                            "SELECT excluded_folders FROM catalog_runs WHERE run_id=? AND excluded_folders=?;");
                        bindText(database.handle, scope.handle, 1, runId);
                        bindText(database.handle, scope.handle, 2, scopeBuffer.GetString());
                        if (sqlite3_step(scope.handle) != SQLITE_ROW) {
                            throw std::runtime_error("The existing publication used different folder exclusions.");
                        }
                    }
                    {
                        auto recordsQuery = prepare(database.handle,
                            "SELECT relative_path,record_json FROM files WHERE last_seen_run=? AND removed_run IS NULL;");
                        bindText(database.handle, recordsQuery.handle, 1, runId);
                        std::size_t matched = 0;
                        const auto changed = [] {
                            throw std::runtime_error("Extraction differs from the committed run; no exports were replaced.");
                        };
                        for (int row; (row = sqlite3_step(recordsQuery.handle)) != SQLITE_DONE;) {
                            if (row != SQLITE_ROW) checkSqlite(row, database.handle, "Reading replayed catalog records");
                            const auto* path = reinterpret_cast<const char*>(sqlite3_column_text(recordsQuery.handle, 0));
                            const auto* json = reinterpret_cast<const char*>(sqlite3_column_text(recordsQuery.handle, 1));
                            const auto found = path ? inputFilePaths.find(path) : inputFilePaths.end();
                            if (!json || found == inputFilePaths.end() ||
                                SerializeMediaRecord(*found->second) != json) changed();
                            ++matched;
                        }
                        if (matched != inputFilePaths.size()) changed();
                    }
                    execute(database.handle, "COMMIT;");
                    records.Finish();
                    checkSqlite(database.Close(), database.handle, "Closing replayed catalog publication");
                    spdlog::info("Catalog run '{}' was already committed.", runId);
                    if (result) result->replayed = true;
                    return true;
                }
                if (step != SQLITE_DONE) checkSqlite(step, database.handle, "Checking catalog publication ID");
            }

            if (!approvedReplacements.empty()) {
                std::map<std::string, std::uint64_t> liveConflicts;
                auto roots = prepare(database.handle,
                    "SELECT library_uid,current_root,generation FROM libraries;");
                for (int step; (step = sqlite3_step(roots.handle)) != SQLITE_DONE;) {
                    if (step != SQLITE_ROW) checkSqlite(step, database.handle, "Checking replacement catalog roots");
                    const auto* uidText = reinterpret_cast<const char*>(sqlite3_column_text(roots.handle, 0));
                    const auto* rootText = reinterpret_cast<const char*>(sqlite3_column_text(roots.handle, 1));
                    if (!uidText || !rootText) throw std::runtime_error("A saved catalog has invalid root identity.");
                    const std::string uid(uidText);
                    if (uid == library.libraryUid) continue;
                    const auto savedRoot = fs::weakly_canonical(CommonUtils::path_from_utf8(rootText));
                    if (isSameOrChildPath(savedRoot, canonicalLibraryRoot) ||
                        isSameOrChildPath(canonicalLibraryRoot, savedRoot)) {
                        liveConflicts.emplace(uid, static_cast<std::uint64_t>(
                            sqlite3_column_int64(roots.handle, 2)));
                    }
                }
                if (liveConflicts != approvedReplacements) {
                    throw std::runtime_error(
                        "The saved catalog overlap set or generation changed before publication; no catalogs were changed.");
                }
                auto remove = prepare(database.handle,
                    "DELETE FROM libraries WHERE library_uid=? AND generation=?;");
                for (const auto& [libraryUid, generation] : approvedReplacements) {
                    bindText(database.handle, remove.handle, 1, libraryUid);
                    checkSqlite(sqlite3_bind_int64(remove.handle, 2,
                        static_cast<sqlite3_int64>(generation)), database.handle,
                        "Binding approved replacement generation");
                    stepDone(database.handle, remove.handle, "Replacing approved saved catalog");
                    if (sqlite3_changes(database.handle) != 1) {
                        throw std::runtime_error(
                            "A saved catalog changed before replacement; no catalogs were changed.");
                    }
                    checkSqlite(sqlite3_reset(remove.handle), database.handle,
                        "Resetting replacement catalog deletion");
                    checkSqlite(sqlite3_clear_bindings(remove.handle), database.handle,
                        "Clearing replacement catalog deletion");
                }
            }
            const auto libraryId = getLibraryId(database.handle, library, libraryRootUtf8, startedUtc);
            const auto reconciliation = measureRemovals(database.handle, libraryId, inputFilePaths,
                canonicalLibraryRoot, library.excludedFolders, failedFiles);
            const auto& removalPreview = reconciliation.preview;
            if (removalPreview.RequiresMassRemovalApproval() && !allowMassRemoval) {
                throw MassRemovalRefused(std::format(
                    "The complete scan would remove {} of {} currently present files; "
                    "explicit allowMassRemoval authorization is required.",
                    removalPreview.filesToRemove, removalPreview.presentFiles));
            }

            auto createRun = prepare(database.handle, partial ? R"sql(
INSERT INTO catalog_runs(run_id,library_id,profile,scope_kind,status,started_utc,extraction_fingerprint,excluded_folders)
VALUES(?,?,?,'partial','running',?,?,?);
)sql" : R"sql(
INSERT INTO catalog_runs(run_id,library_id,profile,scope_kind,status,started_utc,extraction_fingerprint)
VALUES(?,?,?,'full','running',?,?);
)sql");
            bindText(database.handle, createRun.handle, 1, runId);
            checkSqlite(sqlite3_bind_int64(createRun.handle, 2, libraryId),
                database.handle, "Binding library id");
            bindText(database.handle, createRun.handle, 3, library.profile);
            bindText(database.handle, createRun.handle, 4, startedUtc);
            bindText(database.handle, createRun.handle, 5, library.extractionFingerprint);
            if (partial) bindText(database.handle, createRun.handle, 6, scopeBuffer.GetString());
            stepDone(database.handle, createRun.handle, "Starting catalog run");
            createRun = Statement{};

            std::set<std::string> seenAlbums;
            const auto& seenFiles = inputFilePaths;
            for (const auto& album : albums) {
                const auto albumPath = album.path.path().lexically_normal();
                const auto canonicalAlbumPath = fs::weakly_canonical(albumPath, ec);
                const bool rootAlbum = !ec && samePath(canonicalAlbumPath, canonicalLibraryRoot);
                if (ec || (!rootAlbum && !isSameOrChildPath(canonicalAlbumPath, canonicalLibraryRoot))) {
                    throw std::runtime_error("An album is outside the configured library root.");
                }
                const auto albumRelative = rootAlbum ? fs::path(".") :
                    canonicalAlbumPath.lexically_relative(canonicalLibraryRoot);
                if (albumRelative != "." && !isSafeRelative(albumRelative)) {
                    throw std::runtime_error("An album path is not a safe library-relative path.");
                }
                const auto albumRelativeUtf8 = pathString(albumRelative);
                if (!seenAlbums.insert(albumRelativeUtf8).second) {
                    throw std::runtime_error("The complete catalog input contains a duplicate album path.");
                }
                const auto albumPathUtf8 = pathUtf8(canonicalAlbumPath);
                const auto folderUtf8 = pathUtf8(canonicalAlbumPath.filename());
                const auto albumId = getAlbumId(database.handle, libraryId, albumRelativeUtf8,
                    albumPathUtf8, folderUtf8, runId);

                for (const auto& track : album.trackList) {
                    const auto& record = *track.catalogRecord;
                    auto fileRelative = (albumRelative /
                        CommonUtils::path_from_utf8(record.relativePath)).lexically_normal();
                    if (record.relativePath.empty() || !isSafeRelative(fileRelative) ||
                        fileRelative == albumRelative) {
                        throw std::runtime_error("A catalog file path is not a safe library-relative path.");
                    }
                    const auto fileRelativeUtf8 = pathString(fileRelative);
                    records.SetItem({ fileRelativeUtf8, "Publishing complete library records",
                        std::nullopt, std::nullopt, std::nullopt });
                    insertRecord(database.handle, libraryId, albumId, fileRelativeUtf8,
                        record, SerializeMediaRecord(record), runId, startedUtc);
                    records.Advance();
                }
            }

            auto updateUnseenFile = prepare(database.handle, R"sql(
UPDATE files SET removed_run=CASE WHEN ?1 THEN ?2 END,
                 removed_reason=CASE WHEN ?1 THEN 'not_found' END, excluded_by_config=NOT ?1
WHERE library_id=?3 AND relative_path=?4;
)sql");
            for (const auto& [path, absent] : reconciliation.unseenFiles) {
                checkSqlite(sqlite3_bind_int(updateUnseenFile.handle, 1, absent),
                    database.handle, "Binding absence evidence");
                bindText(database.handle, updateUnseenFile.handle, 2, runId);
                checkSqlite(sqlite3_bind_int64(updateUnseenFile.handle, 3, libraryId),
                    database.handle, "Binding library id");
                bindText(database.handle, updateUnseenFile.handle, 4, path);
                stepDone(database.handle, updateUnseenFile.handle, "Reconciling an unseen catalog file");
                checkSqlite(sqlite3_reset(updateUnseenFile.handle), database.handle, "Resetting catalog reconciliation");
            }
            updateUnseenFile = Statement{};

            // Albums holding a failed track keep their previous state until the track can be read again.
            execute(database.handle,
                "CREATE TEMP TABLE IF NOT EXISTS failed_catalog_files(relative_path TEXT PRIMARY KEY);"
                "DELETE FROM temp.failed_catalog_files;");
            {
                auto addFailed = prepare(database.handle,
                    "INSERT OR IGNORE INTO temp.failed_catalog_files(relative_path) VALUES(?);");
                for (const auto& [path, failure] : failedFiles) {
                    bindText(database.handle, addFailed.handle, 1, path);
                    stepDone(database.handle, addFailed.handle, "Indexing failed catalog tracks");
                    checkSqlite(sqlite3_reset(addFailed.handle), database.handle, "Resetting failed track index");
                }
            }

            auto removeMissingAlbums = prepare(database.handle, R"sql(
UPDATE albums AS a
SET excluded_by_config=EXISTS(SELECT 1 FROM files f WHERE f.album_id=a.id AND f.removed_run IS NULL),
    removed_run=CASE WHEN NOT EXISTS(SELECT 1 FROM files f WHERE f.album_id=a.id AND f.removed_run IS NULL) THEN ?1 END,
    removed_reason=CASE WHEN NOT EXISTS(SELECT 1 FROM files f WHERE f.album_id=a.id AND f.removed_run IS NULL) THEN 'not_found' END
WHERE library_id=?2 AND last_seen_run<>?1 AND removed_run IS NULL
 AND (NOT ?3 OR id IN (SELECT album_id FROM files WHERE removed_run=?1))
 AND NOT EXISTS(SELECT 1 FROM files f JOIN temp.failed_catalog_files x ON x.relative_path=f.relative_path
                WHERE f.album_id=a.id);
)sql");
            bindText(database.handle, removeMissingAlbums.handle, 1, runId);
            checkSqlite(sqlite3_bind_int64(removeMissingAlbums.handle, 2, libraryId),
                database.handle, "Binding library id");
            checkSqlite(sqlite3_bind_int(removeMissingAlbums.handle, 3, partial),
                database.handle, "Binding publication scope");
            stepDone(database.handle, removeMissingAlbums.handle, "Soft-removing absent catalog albums");
            removeMissingAlbums = Statement{};
            execute(database.handle, "DELETE FROM temp.failed_catalog_files;");
            recordCatalogFailures(database.handle, libraryId, failedFiles, library.excludedFolders, runId,
                startedUtc);

            auto finishRun = prepare(database.handle, R"sql(
UPDATE catalog_runs SET status='committed',committed_utc=?,album_count=?,file_count=?
WHERE run_id=?;
)sql");
            bindText(database.handle, finishRun.handle, 1, utcNow());
            checkSqlite(sqlite3_bind_int64(finishRun.handle, 2,
                static_cast<sqlite3_int64>(seenAlbums.size())), database.handle, "Binding album count");
            checkSqlite(sqlite3_bind_int64(finishRun.handle, 3,
                static_cast<sqlite3_int64>(seenFiles.size())), database.handle, "Binding file count");
            bindText(database.handle, finishRun.handle, 4, runId);
            stepDone(database.handle, finishRun.handle, "Committing full catalog run");
            finishRun = Statement{};

            auto updateGeneration = prepare(database.handle,
                "UPDATE libraries SET generation=generation+1,updated_utc=? WHERE id=?;");
            bindText(database.handle, updateGeneration.handle, 1, utcNow());
            checkSqlite(sqlite3_bind_int64(updateGeneration.handle, 2, libraryId),
                database.handle, "Binding library id");
            stepDone(database.handle, updateGeneration.handle, "Updating catalog generation");
            updateGeneration = Statement{};

            execute(database.handle, "COMMIT;");
            records.Finish();
            if (!outputDirectory.IsAnchored(databaseParent)) {
                throw std::runtime_error("Database output directory changed during import.");
            }
            checkSqlite(database.Close(), database.handle, "Closing catalog database");
            spdlog::info("Shared catalog updated: library '{}', {} album(s).",
                library.libraryUid, albums.size());
            if (result) result->filesRemoved = removalPreview.filesToRemove;
        }
        catch (...) {
            sqlite3_exec(database.handle, "ROLLBACK;", nullptr, nullptr, nullptr);
            throw;
        }
        return true;
    }
    catch (const MassRemovalRefused& error) {
        RunLogging::ReportDiagnostic({ "catalog-mass-removal-required",
            std::format("Shared catalog import failed for '{}': {}", pathUtf8(databasePath), error.what()),
            pathUtf8(library.currentRoot),
            { "Confirm the catalog update to mark the missing files absent. Audio files are not deleted.",
              "Otherwise restore or reselect the moved folders and scan again." }, false });
        return false;
    }
    catch (const std::exception& error) {
        spdlog::error("Shared catalog import failed for '{}': {}",
            pathUtf8(databasePath), error.what());
        return false;
    }
}

bool CatalogDatabase::PreviewReconciliation(const DirectoryContentEntryList& albums,
    const CatalogLibraryOptions& library, const std::filesystem::path& databasePath,
    CatalogRemovalPreview& preview)
{
    try {
        if (library.libraryUid.empty() || library.name.empty() ||
            library.currentRoot.empty() || library.profile.empty() ||
            library.scope != (library.excludedFolders.empty() ? "full" : "partial")) {
            throw std::runtime_error("A stable library UID, name, root, profile and consistent scope are required.");
        }
        const auto canonicalLibraryRoot = requireReachableLibraryRoot(library.currentRoot);
        const auto inputFilePaths = indexInputRecords(albums, canonicalLibraryRoot, library.excludedFolders);
        const auto failedFiles = indexFailures(library.failures, canonicalLibraryRoot, library.excludedFolders,
            inputFilePaths);
        std::error_code ec;
        const auto absoluteDatabase = fs::absolute(databasePath, ec).lexically_normal();
        if (ec || absoluteDatabase.filename().empty()) {
            throw std::runtime_error("Cannot resolve database destination.");
        }
        if (isSameOrChildPath(fs::weakly_canonical(absoluteDatabase, ec), canonicalLibraryRoot) || ec) {
            throw std::runtime_error("Database destination must not be inside the source library.");
        }
        std::string storageError;
        if (!PlatformUtils::IsLocalCatalogStorage(absoluteDatabase,
                library.storageKind, storageError)) {
            throw std::runtime_error(storageError);
        }
        const bool databaseExists = fs::exists(absoluteDatabase, ec);
        if (ec) throw std::runtime_error("Cannot inspect catalog database: " + ec.message());
        if (!databaseExists) {
            preview = {};
            return true;
        }

        Database database;
        const auto databasePathUtf8 = pathUtf8(absoluteDatabase);
#ifdef _WIN32
        const int openResult = sqlite3_open_v2(databasePathUtf8.c_str(), &database.handle,
            SQLITE_OPEN_READONLY, "win32-longpath");
#else
        const int openResult = sqlite3_open_v2(databasePathUtf8.c_str(), &database.handle,
            SQLITE_OPEN_READONLY, nullptr);
#endif
        checkSqlite(openResult, database.handle, "Opening shared catalog for reconciliation preview");
        checkSqlite(sqlite3_busy_timeout(database.handle, 5000), database.handle,
            "Setting catalog preview busy timeout");
        validateSchema(database.handle);
        execute(database.handle, "PRAGMA query_only=ON;");
        execute(database.handle, "BEGIN;");
        {
            auto findLibrary = prepare(database.handle,
                "SELECT id,current_root,generation FROM libraries WHERE library_uid=?;");
            bindText(database.handle, findLibrary.handle, 1, library.libraryUid);
            const int result = sqlite3_step(findLibrary.handle);
            if (result == SQLITE_DONE) {
                preview = {};
            }
            else {
                if (result != SQLITE_ROW) {
                    checkSqlite(result, database.handle, "Finding library for reconciliation preview");
                }
                requireUnchangedRoot(CommonUtils::path_from_utf8(
                    reinterpret_cast<const char*>(sqlite3_column_text(findLibrary.handle, 1))), canonicalLibraryRoot);
                preview = measureRemovals(database.handle,
                    sqlite3_column_int64(findLibrary.handle, 0), inputFilePaths,
                    canonicalLibraryRoot, library.excludedFolders, failedFiles).preview;
                preview.generation = static_cast<std::uint64_t>(sqlite3_column_int64(findLibrary.handle, 2));
            }
        }
        execute(database.handle, "COMMIT;");
        const int closeResult = database.Close();
        checkSqlite(closeResult, database.handle, "Closing reconciliation preview database");
        return true;
    }
    catch (const std::exception& error) {
        spdlog::error("Cannot preview shared catalog reconciliation: {}", error.what());
        return false;
    }
}

bool CatalogDatabase::ReadExtractionCache(const std::filesystem::path& databasePath,
    const CatalogLibraryOptions& library, std::map<std::string, MediaRecord>& records)
{
    records.clear();
    if (library.extractionFingerprint.empty()) return true;
    try {
        const auto absoluteDatabase = fs::weakly_canonical(fs::absolute(databasePath));
        const auto root = fs::canonical(library.currentRoot);
        if (isSameOrChildPath(absoluteDatabase, root) || isSameOrChildPath(root, absoluteDatabase)) {
            throw std::runtime_error("The catalog database overlaps the source library.");
        }
        std::string storageError;
        if (!PlatformUtils::IsLocalCatalogStorage(absoluteDatabase, library.storageKind, storageError)) {
            throw std::runtime_error(storageError);
        }
        if (!fs::exists(absoluteDatabase)) return true;

        Database database;
        const auto databasePathUtf8 = pathUtf8(absoluteDatabase);
#ifdef _WIN32
        const auto* vfs = "win32-longpath";
#else
        const char* vfs = nullptr;
#endif
        checkSqlite(sqlite3_open_v2(databasePathUtf8.c_str(), &database.handle, SQLITE_OPEN_READONLY, vfs),
            database.handle, "Opening catalog extraction cache");
        checkSqlite(sqlite3_busy_timeout(database.handle, 5000), database.handle,
            "Setting catalog extraction cache busy timeout");
        if (!hasCatalogVersion(database.handle)) {
            throw std::runtime_error("The catalog database has an unsupported schema version.");
        }
        validateSchema(database.handle);
        auto query = prepare(database.handle, R"sql(
SELECT l.current_root, f.relative_path, f.record_json
FROM libraries l
JOIN current_files f ON f.library_id=l.id
JOIN catalog_runs r ON r.run_id=f.last_seen_run AND r.library_id=l.id
WHERE l.library_uid=? AND l.lifecycle_state='active' AND r.status='committed' AND r.extraction_fingerprint=?;
)sql");
        bindText(database.handle, query.handle, 1, library.libraryUid);
        bindText(database.handle, query.handle, 2, library.extractionFingerprint);
        std::map<std::string, MediaRecord> loaded;
        const auto absoluteRoot = fs::absolute(library.currentRoot).lexically_normal();
        RunLogging::PhaseProgress restoring("Reading previous catalog", std::nullopt,
            "records", "", "scan.preparation");
        std::optional<std::string> checkedRoot;
        for (;;) {
            const int step = sqlite3_step(query.handle);
            if (step == SQLITE_DONE) break;
            if (step != SQLITE_ROW) checkSqlite(step, database.handle, "Reading catalog extraction cache");
            const auto text = [&](int column) {
                const auto* value = sqlite3_column_text(query.handle, column);
                if (!value) throw std::runtime_error("Missing catalog extraction cache data.");
                return std::string_view(reinterpret_cast<const char*>(value),
                    static_cast<std::size_t>(sqlite3_column_bytes(query.handle, column)));
            };
            const auto storedRoot = text(0);
            if (!checkedRoot || *checkedRoot != storedRoot) {
                if (!samePath(root, CommonUtils::path_from_utf8(std::string(storedRoot)))) return true;
                checkedRoot = storedRoot;
            }
            const auto relativePath = CommonUtils::path_from_utf8(std::string(text(1)));
            if (!isSafeRelative(relativePath)) {
                throw std::runtime_error("Unsafe path in catalog extraction cache.");
            }
            const auto json = text(2);
            rapidjson::Document document;
            document.Parse(json.data(), json.size());
            auto record = document.HasParseError() ? std::nullopt : ParseMediaRecord(document);
            if (!record || !loaded.emplace(
                    pathUtf8((absoluteRoot / relativePath).lexically_normal()),
                    std::move(*record)).second) {
                throw std::runtime_error("Invalid or duplicate record in catalog extraction cache.");
            }
            restoring.Advance();
        }
        restoring.Finish();
        records = std::move(loaded);
        return true;
    }
    catch (const std::exception& error) {
        spdlog::error("Cannot read catalog extraction cache: {}", error.what());
        return false;
    }
}

namespace {
bool catalogDatabaseMissing(const fs::path& databasePath)
{
    std::error_code ec;
    const auto status = fs::status(databasePath, ec);
    if (status.type() == fs::file_type::not_found) return true;
    if (ec) throw std::runtime_error("Cannot inspect catalog database: " + ec.message());
    return false;
}

void openCatalogSnapshot(Database& database, const fs::path& databasePath, std::string_view storageKind)
{
    if (catalogDatabaseMissing(databasePath)) {
        throw std::runtime_error("No catalog database exists yet at '" + pathUtf8(databasePath) +
            "'. Build a catalog to create it.");
    }
    const auto file = fs::canonical(databasePath);
    std::string error;
    if (!PlatformUtils::IsLocalCatalogStorage(file, storageKind, error)) throw std::runtime_error(error);
    const auto path = pathUtf8(file);
#ifdef _WIN32
    const auto* vfs = "win32-longpath";
#else
    const char* vfs = nullptr;
#endif
    checkSqlite(sqlite3_open_v2(path.c_str(), &database.handle, SQLITE_OPEN_READONLY, vfs),
        database.handle, "Opening catalog snapshot");
    checkSqlite(sqlite3_busy_timeout(database.handle, 5000), database.handle, "Setting catalog busy timeout");
}

void validateCatalogContract(sqlite3* db)
{
    Database expected;
    checkSqlite(sqlite3_open(":memory:", &expected.handle), expected.handle, "Opening reference catalog");
    createSchema(expected.handle);
    if (pragmaInteger(db, "PRAGMA user_version;") == 4) {
        upgradeScopedRuns(expected.handle);
    }
    const auto rows = [](sqlite3* handle, const char* sql) {
        auto query = prepare(handle, sql);
        std::set<std::vector<std::string>> result;
        int step;
        while ((step = sqlite3_step(query.handle)) == SQLITE_ROW) {
            std::vector<std::string> row;
            for (int column = 0; column < sqlite3_column_count(query.handle); ++column) {
                const auto* text = reinterpret_cast<const char*>(sqlite3_column_text(query.handle, column));
                row.emplace_back(text ? text : "", sqlite3_column_bytes(query.handle, column));
            }
            result.insert(std::move(row));
        }
        if (step != SQLITE_DONE) checkSqlite(step, handle, "Reading catalog contract");
        return result;
    };
    const auto requireExpectedRows = [&](const char* sql, const char* description) {
        const auto actual = rows(db, sql);
        for (const auto& row : rows(expected.handle, sql)) {
            if (!actual.contains(row)) {
                throw std::runtime_error(std::string("Missing or incompatible catalog ") + description + ": " +
                    row[0] + (row[1].empty() ? "" : "." + row[1]));
            }
        }
    };
    requireExpectedRows("SELECT name,type,sql FROM sqlite_schema WHERE sql IS NOT NULL AND name NOT LIKE 'sqlite_%' "
        "AND name!='library_status';",
        "schema object");
    const auto expectedStatusView = rows(expected.handle,
        "SELECT name,type,sql FROM sqlite_schema WHERE name='library_status';");
    const auto actualStatusView = rows(db,
        "SELECT name,type,sql FROM sqlite_schema WHERE name='library_status';");
    const auto normalizeSql = [](std::string value) {
        std::string normalized;
        normalized.reserve(value.size());
        bool lineComment = false;
        for (const auto character : value) {
            if (lineComment) {
                if (character == '\n') lineComment = false;
                continue;
            }
            if (character == '-' && !normalized.empty() && normalized.back() == '-') {
                normalized.pop_back();
                lineComment = true;
                continue;
            }
            if (std::isspace(static_cast<unsigned char>(character)) != 0 || character == ';') continue;
            normalized.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(character))));
        }
        return normalized;
    };
    bool compatibleStatusView = expectedStatusView.size() == 1 && actualStatusView.size() == 1 &&
        expectedStatusView.begin()->at(0) == actualStatusView.begin()->at(0) &&
        expectedStatusView.begin()->at(1) == actualStatusView.begin()->at(1);
    if (compatibleStatusView) {
        const auto expectedDefinition = normalizeSql(expectedStatusView.begin()->at(2));
        const auto actualDefinition = normalizeSql(actualStatusView.begin()->at(2));
        compatibleStatusView = actualDefinition == expectedDefinition;
        constexpr std::string_view runIdColumn = "r.run_idaslatest_full_run_id,";
        const auto runIdPosition = expectedDefinition.find(runIdColumn);
        if (!compatibleStatusView && runIdPosition != std::string::npos) {
            auto legacyDefinition = expectedDefinition;
            legacyDefinition.erase(runIdPosition, runIdColumn.size());
            compatibleStatusView = actualDefinition == legacyDefinition;
        }
    }
    if (!compatibleStatusView) {
        throw std::runtime_error("Missing or incompatible catalog schema object: library_status.view");
    }
    requireExpectedRows("SELECT object_name,column_name FROM schema_docs;", "schema documentation");
    requireExpectedRows("SELECT domain,value FROM enum_docs;", "enum documentation");

    if (pragmaInteger(db, R"sql(
SELECT EXISTS(SELECT 1 FROM catalog_runs WHERE status!='committed' OR committed_utc IS NULL
              OR committed_utc='' OR album_count<0 OR file_count<0);
)sql")) throw std::runtime_error("Catalog contains an invalid committed run.");
    const auto verifyReferences = [&](const char* table) {
        const auto sql = std::string("SELECT EXISTS(SELECT 1 FROM ") + table + R"sql( item
WHERE NOT EXISTS (SELECT 1 FROM catalog_runs r WHERE r.run_id=item.first_seen_run AND r.library_id=item.library_id)
   OR NOT EXISTS (SELECT 1 FROM catalog_runs r WHERE r.run_id=item.last_seen_run AND r.library_id=item.library_id)
   OR (item.removed_run IS NOT NULL AND NOT EXISTS
       (SELECT 1 FROM catalog_runs r WHERE r.run_id=item.removed_run AND r.library_id=item.library_id)));
)sql";
        if (pragmaInteger(db, sql.c_str())) {
            throw std::runtime_error(std::string("Invalid catalog run reference in ") + table);
        }
    };
    verifyReferences("albums");
    verifyReferences("files");
}
}

bool CatalogDatabase::Validate(const std::filesystem::path& databasePath, std::string_view storageKind)
{
    try {
        Database database;
        openCatalogSnapshot(database, databasePath, storageKind);
        execute(database.handle, "BEGIN;");
        if (!hasCatalogVersion(database.handle)) {
            throw std::runtime_error("The catalog database has an unsupported schema version.");
        }
        validateSchema(database.handle);
        auto integrity = prepare(database.handle, "PRAGMA integrity_check;");
        if (sqlite3_step(integrity.handle) != SQLITE_ROW) {
            throw std::runtime_error("SQLite integrity_check returned no result.");
        }
        const auto* result = reinterpret_cast<const char*>(sqlite3_column_text(integrity.handle, 0));
        if (!result || std::string_view(result) != "ok") {
            throw std::runtime_error(std::string("SQLite integrity_check: ") + (result ? result : "invalid result"));
        }
        auto foreignKeys = prepare(database.handle, "PRAGMA foreign_key_check;");
        const int step = sqlite3_step(foreignKeys.handle);
        if (step == SQLITE_ROW) {
            const auto* table = reinterpret_cast<const char*>(sqlite3_column_text(foreignKeys.handle, 0));
            throw std::runtime_error(std::string("Invalid foreign key in table ") + (table ? table : "(unknown)"));
        }
        if (step != SQLITE_DONE) checkSqlite(step, database.handle, "Checking catalog foreign keys");
        validateCatalogContract(database.handle);
        return true;
    }
    catch (const std::exception& error) {
        spdlog::error("Catalog validation failed: {}", error.what());
        return false;
    }
}

bool CatalogDatabase::VerifyCommittedRun(const std::filesystem::path& databasePath, std::string_view libraryUid,
    std::string_view runId, std::string_view storageKind)
{
    try {
        Database database;
        openCatalogSnapshot(database, databasePath, storageKind);
        auto run = prepare(database.handle, R"sql(
SELECT 1 FROM catalog_runs r JOIN libraries l ON l.id=r.library_id
WHERE r.run_id=? AND l.library_uid=? AND r.status='committed' AND r.committed_utc IS NOT NULL;
)sql");
        bindText(database.handle, run.handle, 1, runId);
        bindText(database.handle, run.handle, 2, libraryUid);
        const int step = sqlite3_step(run.handle);
        if (step == SQLITE_ROW) return true;
        if (step != SQLITE_DONE) checkSqlite(step, database.handle, "Checking catalog export provenance");
        throw std::runtime_error("The producing run is not a committed run of the selected library.");
    }
    catch (const std::exception& error) {
        spdlog::error("Cannot verify catalog export provenance: {}", error.what());
        return false;
    }
}

bool CatalogDatabase::Backup(const std::filesystem::path& databasePath, const std::filesystem::path& destination,
    std::string_view storageKind)
{
    try {
        Database database;
        openCatalogSnapshot(database, databasePath, storageKind);
        if (!hasCatalogVersion(database.handle)) {
            throw std::runtime_error("The catalog database has an unsupported schema version.");
        }
        std::string error;
        if (!PlatformUtils::IsLocalCatalogStorage(destination.parent_path(), "auto", error)) {
            throw std::runtime_error(error);
        }
        const auto status = fs::symlink_status(destination);
        if (status.type() != fs::file_type::not_found) {
            throw std::runtime_error("The backup destination already exists.");
        }
        auto backup = prepare(database.handle, "VACUUM INTO ?;");
        bindText(database.handle, backup.handle, 1, pathUtf8(destination));
        stepDone(database.handle, backup.handle, "Creating consistent catalog backup");
        return Validate(destination, "auto");
    }
    catch (const std::exception& error) {
        spdlog::error("Catalog backup failed: {}", error.what());
        return false;
    }
}

bool CatalogDatabase::ForgetLibrary(const std::filesystem::path& databasePath,
    const CatalogLibraryInfo& library, std::string_view storageKind)
{
    try {
        const auto absoluteDatabase = fs::canonical(databasePath);
        std::string error;
        if (!PlatformUtils::IsLocalCatalogStorage(absoluteDatabase, storageKind, error)) {
            throw std::runtime_error(error);
        }
        Database database;
        const auto path = pathUtf8(absoluteDatabase);
#ifdef _WIN32
        const auto* vfs = "win32-longpath";
#else
        const char* vfs = nullptr;
#endif
        checkSqlite(sqlite3_open_v2(path.c_str(), &database.handle, SQLITE_OPEN_READWRITE, vfs),
            database.handle, "Opening catalog for soft forget");
        checkSqlite(sqlite3_busy_timeout(database.handle, 5000), database.handle, "Setting catalog busy timeout");
        if (!hasCatalogVersion(database.handle)) {
            throw std::runtime_error("The catalog database has an unsupported schema version.");
        }
        validateSchema(database.handle);
        execute(database.handle, "PRAGMA synchronous=FULL;");
        auto update = prepare(database.handle, R"sql(
UPDATE libraries SET lifecycle_state='forgotten',updated_utc=?,generation=generation+1
WHERE library_uid=? AND generation=? AND lifecycle_state='active';
)sql");
        bindText(database.handle, update.handle, 1, utcNow());
        bindText(database.handle, update.handle, 2, library.libraryUid);
        checkSqlite(sqlite3_bind_int64(update.handle, 3, static_cast<sqlite3_int64>(library.generation)),
            database.handle, "Binding confirmed catalog generation");
        stepDone(database.handle, update.handle, "Soft-forgetting catalog library");
        if (sqlite3_changes(database.handle) != 1) {
            throw std::runtime_error("The catalog changed after selection; refresh the inventory and try again.");
        }
        return true;
    }
    catch (const std::exception& error) {
        spdlog::error("Cannot forget catalog '{}': {}", library.name, error.what());
        return false;
    }
}

bool CatalogDatabase::DeleteLibrary(const fs::path& databasePath, const CatalogLibraryInfo& library,
    std::string_view storageKind)
{
    try {
        const auto absoluteDatabase = fs::canonical(databasePath);
        std::string error;
        if (!PlatformUtils::IsLocalCatalogStorage(absoluteDatabase, storageKind, error)) {
            throw std::runtime_error(error);
        }
        Database database;
        const auto path = pathUtf8(absoluteDatabase);
#ifdef _WIN32
        const auto* vfs = "win32-longpath";
#else
        const char* vfs = nullptr;
#endif
        checkSqlite(sqlite3_open_v2(path.c_str(), &database.handle, SQLITE_OPEN_READWRITE, vfs),
            database.handle, "Opening catalog for permanent collection removal");
        checkSqlite(sqlite3_busy_timeout(database.handle, 5000), database.handle,
            "Setting catalog removal busy timeout");
        if (!hasCatalogVersion(database.handle)) {
            throw std::runtime_error("The catalog database has an unsupported schema version.");
        }
        validateSchema(database.handle);
        execute(database.handle, "PRAGMA foreign_keys=ON;");
        execute(database.handle, "PRAGMA synchronous=FULL;");
        execute(database.handle, "BEGIN IMMEDIATE;");
        auto remove = prepare(database.handle,
            "DELETE FROM libraries WHERE library_uid=? AND generation=? AND current_root=?;");
        bindText(database.handle, remove.handle, 1, library.libraryUid);
        checkSqlite(sqlite3_bind_int64(remove.handle, 2,
            static_cast<sqlite3_int64>(library.generation)), database.handle,
            "Binding selected catalog generation");
        bindText(database.handle, remove.handle, 3, pathUtf8(library.currentRoot));
        stepDone(database.handle, remove.handle, "Deleting catalog collection");
        if (sqlite3_changes(database.handle) != 1) {
            throw std::runtime_error("The catalog changed after selection; refresh and try again.");
        }
        execute(database.handle, "COMMIT;");
        return true;
    }
    catch (const std::exception& error) {
        spdlog::error("Cannot permanently remove catalog '{}': {}", library.name, error.what());
        return false;
    }
}

bool CatalogDatabase::RelinkLibrary(const fs::path& databasePath, const CatalogLibraryInfo& library,
    const fs::path& newRoot, std::string_view storageKind)
{
    try {
        if (PlatformUtils::IsLinkOrReparsePoint(newRoot)) {
            throw std::runtime_error("The new root must not be a link or reparse point.");
        }
        const auto root = requireReachableLibraryRoot(newRoot);
        const auto file = fs::canonical(databasePath);
        if (isSameOrChildPath(file, root) || isSameOrChildPath(root, file) ||
            isSameOrChildPath(file, library.currentRoot)) {
            throw std::runtime_error("Catalog database overlaps a source root.");
        }
        if (samePath(root, library.currentRoot)) throw std::runtime_error("The root is unchanged.");
        std::string error;
        if (!PlatformUtils::IsLocalCatalogStorage(file, storageKind, error)) throw std::runtime_error(error);
        Database database;
#ifdef _WIN32
        const auto* vfs = "win32-longpath";
#else
        const char* vfs = nullptr;
#endif
        const int opened = sqlite3_open_v2(pathUtf8(file).c_str(), &database.handle, SQLITE_OPEN_READWRITE, vfs);
        auto* db = database.handle;
        checkSqlite(opened, db, "Opening catalog for relink");
        checkSqlite(sqlite3_busy_timeout(db, 5000), db, "Setting catalog busy timeout");
        if (!hasCatalogVersion(db)) {
            throw std::runtime_error("The catalog database has an unsupported schema version.");
        }
        validateSchema(db);
        execute(db, "PRAGMA synchronous=FULL;");
        execute(db, "BEGIN IMMEDIATE;");
        sqlite3_int64 id = 0;
        {
            auto roots = prepare(db, "SELECT id,library_uid,current_root,generation,lifecycle_state FROM libraries;");
            for (int result; (result = sqlite3_step(roots.handle)) != SQLITE_DONE;) {
                if (result != SQLITE_ROW) checkSqlite(result, db, "Checking registered library roots");
                const auto text = [&](int column) {
                    return std::string_view(reinterpret_cast<const char*>(sqlite3_column_text(roots.handle, column)));
                };
                const auto other = CommonUtils::path_from_utf8(std::string(text(2)));
                if (text(1) == library.libraryUid) {
                    if (!samePath(other, library.currentRoot) ||
                        sqlite3_column_int64(roots.handle, 3) != static_cast<sqlite3_int64>(library.generation) ||
                        text(4) != "active") {
                        throw std::runtime_error("The catalog changed after selection; refresh and try again.");
                    }
                    id = sqlite3_column_int64(roots.handle, 0);
                }
                else {
                    const auto otherKey = fs::weakly_canonical(other);
                    if (isSameOrChildPath(root, otherKey) || isSameOrChildPath(otherKey, root)) {
                        throw std::runtime_error("New root overlaps a registered library: '" + pathUtf8(other) + "'.");
                    }
                }
            }
        }
        if (id == 0) throw std::runtime_error("The selected library no longer exists.");
        {
            auto files = prepare(db, "SELECT relative_path,size_bytes,modified_utc,sha256 FROM current_files WHERE library_id=?;");
            checkSqlite(sqlite3_bind_int64(files.handle, 1, id), db, "Binding relink library");
            bool matched = false;
            for (int result; (result = sqlite3_step(files.handle)) != SQLITE_DONE;) {
                if (result != SQLITE_ROW) checkSqlite(result, db, "Reading relink evidence");
                const auto relative = CommonUtils::path_from_utf8(
                    reinterpret_cast<const char*>(sqlite3_column_text(files.handle, 0)));
                if (!isSafeRelative(relative)) throw std::runtime_error("Unsafe relative path in catalog evidence.");
                auto candidate = newRoot;
                for (const auto& component : relative) {
                    candidate /= component;
                    if (PlatformUtils::IsLinkOrReparsePoint(candidate)) {
                        throw std::runtime_error("Relink refuses linked paths: '" + pathUtf8(candidate) + "'.");
                    }
                }
                const auto* timestamp = reinterpret_cast<const char*>(sqlite3_column_text(files.handle, 2));
                const auto* digest = reinterpret_cast<const char*>(sqlite3_column_text(files.handle, 3));
                const auto size = static_cast<std::uintmax_t>(sqlite3_column_int64(files.handle, 1));
                const auto matchesSnapshot = [&] {
                    if (!samePath(fs::canonical(newRoot), root)) return false;
                    return fs::is_regular_file(fs::symlink_status(candidate)) &&
                        isSameOrChildPath(fs::canonical(candidate), root) && fs::file_size(candidate) == size &&
                        timestamp && CommonUtils::fileModificationTimeUtc(candidate) == std::string_view(timestamp);
                };
                if (!matchesSnapshot() ||
                    (digest && (DecodeAnalyzer::FileSha256(candidate) != std::string_view(digest) || !matchesSnapshot()))) {
                    throw std::runtime_error("File evidence does not match at '" + pathUtf8(candidate) +
                        "'. To catalog a different library, assign a new library ID.");
                }
                matched = true;
            }
            if (!matched) throw std::runtime_error("There are no current files to establish library continuity.");
        }
        const auto now = utcNow();
        auto update = prepare(db,
            "UPDATE libraries SET current_root=?,updated_utc=?,generation=generation+1 WHERE id=?;");
        bindText(db, update.handle, 1, pathUtf8(root));
        bindText(db, update.handle, 2, now);
        checkSqlite(sqlite3_bind_int64(update.handle, 3, id), db, "Binding relink library");
        stepDone(db, update.handle, "Updating catalog root");
        auto albumPaths = prepare(db,
            "UPDATE albums SET album_path=CASE WHEN relative_path='.' THEN ? ELSE ?||relative_path END,"
            " folder=CASE WHEN relative_path='.' THEN ? ELSE folder END WHERE library_id=?;");
        auto prefix = pathString(root);
        if (!prefix.ends_with('/')) prefix += '/';
        bindText(db, albumPaths.handle, 1, pathString(root));
        bindText(db, albumPaths.handle, 2, prefix);
        bindText(db, albumPaths.handle, 3, pathUtf8(root.filename()));
        checkSqlite(sqlite3_bind_int64(albumPaths.handle, 4, id), db, "Binding library album paths");
        stepDone(db, albumPaths.handle, "Updating catalog album paths");
        recordLibraryRoot(db, id, pathUtf8(root), now);
        execute(db, "COMMIT;");
        return true;
    }
    catch (const std::exception& error) {
        spdlog::error("Cannot relink catalog '{}': {}", library.name, error.what());
        return false;
    }
}

bool CatalogDatabase::ReadAlbums(const std::filesystem::path& databasePath,
    const std::vector<std::string>& libraryUids, DirectoryContentEntryList& albums,
    std::string_view storageKind, std::span<const CatalogLibraryInfo> expected,
    const SourceFolderScope::Libraries& exclusions)
{
    try {
        std::error_code ec;
        const auto absoluteDatabase = fs::absolute(databasePath, ec).lexically_normal();
        if (ec || absoluteDatabase.filename().empty()) {
            throw std::runtime_error("Cannot resolve catalog database path.");
        }
        std::string storageError;
        if (!PlatformUtils::IsLocalCatalogStorage(absoluteDatabase, storageKind, storageError)) {
            throw std::runtime_error(storageError);
        }
        Database database;
        const auto databasePathUtf8 = pathUtf8(absoluteDatabase);
#ifdef _WIN32
        const int openResult = sqlite3_open_v2(databasePathUtf8.c_str(), &database.handle,
            SQLITE_OPEN_READONLY, "win32-longpath");
#else
        const int openResult = sqlite3_open_v2(databasePathUtf8.c_str(), &database.handle,
            SQLITE_OPEN_READONLY, nullptr);
#endif
        checkSqlite(openResult, database.handle, "Opening shared catalog database for reading");
        checkSqlite(sqlite3_busy_timeout(database.handle, 5000), database.handle,
            "Setting catalog reader busy timeout");
        if (!hasCatalogVersion(database.handle)) {
            throw std::runtime_error("The catalog database has an unsupported schema version.");
        }
        validateSchema(database.handle);
        execute(database.handle, "PRAGMA query_only=ON;");
        execute(database.handle, "BEGIN;");

        const std::set<std::string> selected(libraryUids.begin(), libraryUids.end());
        if (!expected.empty()) {
            auto unchecked = selected;
            auto snapshot = prepare(database.handle, R"sql(
SELECT 1 FROM libraries
WHERE library_uid=? AND generation=? AND current_root=? AND lifecycle_state='active';
)sql");
            for (const auto& library : expected) {
                if (unchecked.erase(library.libraryUid) != 1) {
                    throw std::runtime_error("Catalog inventory does not match the requested library IDs.");
                }
                bindText(database.handle, snapshot.handle, 1, library.libraryUid);
                checkSqlite(sqlite3_bind_int64(snapshot.handle, 2, static_cast<sqlite3_int64>(library.generation)),
                    database.handle, "Binding expected catalog generation");
                bindText(database.handle, snapshot.handle, 3, pathUtf8(library.currentRoot));
                const int result = sqlite3_step(snapshot.handle);
                if (result == SQLITE_DONE) {
                    throw std::runtime_error("Catalog '" + library.libraryUid + "' changed since selection; refresh and retry.");
                }
                if (result != SQLITE_ROW) checkSqlite(result, database.handle, "Checking selected catalog generation");
                checkSqlite(sqlite3_reset(snapshot.handle), database.handle, "Resetting selected catalog generation query");
            }
            if (!unchecked.empty()) {
                throw std::runtime_error("Catalog inventory does not cover all requested library IDs.");
            }
        }

        struct AlbumRecords {
            std::string libraryUid;
            std::string libraryRoot;
            std::string relativePath;
            std::string folder;
            std::vector<std::string> records;
        };
        std::map<std::pair<std::string, std::string>, AlbumRecords> grouped;
        auto query = prepare(database.handle, R"sql(
SELECT l.library_uid,l.current_root,a.relative_path,a.folder,f.record_json,f.relative_path
FROM current_files f
JOIN current_albums a ON a.id=f.album_id
JOIN libraries l ON l.id=a.library_id
WHERE l.lifecycle_state='active'
ORDER BY l.library_uid,a.relative_path,f.relative_path;
)sql");

        for (;;) {
            const int result = sqlite3_step(query.handle);
            if (result == SQLITE_DONE) break;
            if (result != SQLITE_ROW) checkSqlite(result, database.handle, "Reading current catalog records");
            const auto columnText = [&](int index, const char* field) {
                const auto* value = sqlite3_column_text(query.handle, index);
                if (value == nullptr) {
                    throw std::runtime_error(std::string("Catalog database contains a NULL ") + field + ".");
                }
                const int length = sqlite3_column_bytes(query.handle, index);
                return std::string(reinterpret_cast<const char*>(value),
                    static_cast<std::size_t>(length));
            };
            const auto uid = columnText(0, "library UID");
            if (!selected.empty() && !selected.contains(uid)) continue;
            const auto root = columnText(1, "current library root");
            const auto relativePath = columnText(2, "album relative path");
            const auto folder = columnText(3, "album folder");
            const auto recordJson = columnText(4, "record JSON");
            const auto fileRelativePath = columnText(5, "file relative path");
            if ((relativePath != "." && !isSafeRelative(CommonUtils::path_from_utf8(relativePath))) ||
                !isSafeRelative(CommonUtils::path_from_utf8(fileRelativePath))) {
                throw std::runtime_error("Catalog database contains an unsafe library-relative path.");
            }
            if (const auto scope = exclusions.find(uid); scope != exclusions.end() &&
                SourceFolderScope::Excludes(scope->second, CommonUtils::path_from_utf8(fileRelativePath))) continue;
            rapidjson::Document record;
            record.Parse(recordJson.c_str(), recordJson.size());
            if (record.HasParseError() || !record.IsObject() ||
                !record.HasMember("schemaVersion")) {
                throw std::runtime_error("Catalog database contains an invalid media record JSON object.");
            }
            auto& target = grouped[{ uid, relativePath }];
            target.libraryUid = uid;
            target.libraryRoot = root;
            target.relativePath = relativePath;
            target.folder = folder;
            target.records.push_back(recordJson);
        }
        query = Statement{};

        if (grouped.empty()) {
            execute(database.handle, "COMMIT;");
            checkSqlite(database.Close(), database.handle, "Closing read-only catalog database");
            albums.clear();
            return true;
        }

        rapidjson::Document document;
        document.SetArray();
        auto& allocator = document.GetAllocator();
        for (const auto& [key, album] : grouped) {
            (void)key;
            const auto root = CommonUtils::path_from_utf8(album.libraryRoot);
            const auto albumRelative = CommonUtils::path_from_utf8(album.relativePath);
            const auto albumPath = (root / albumRelative).lexically_normal();
            rapidjson::Value value(rapidjson::kObjectType);
            const auto albumPathUtf8 = pathUtf8(albumPath);
            value.AddMember("Album Path",
                rapidjson::Value(albumPathUtf8.c_str(), allocator), allocator);
            value.AddMember("Folder",
                rapidjson::Value(album.folder.c_str(), allocator), allocator);
            value.AddMember("Library Root",
                rapidjson::Value(album.libraryRoot.c_str(), allocator), allocator);
            rapidjson::Value tracks(rapidjson::kArrayType);
            for (const auto& recordJson : album.records) {
                rapidjson::Document record;
                record.Parse(recordJson.c_str(), recordJson.size());
                if (record.HasParseError() || !record.IsObject()) {
                    throw std::runtime_error("Catalog database record JSON became invalid while loading.");
                }
                rapidjson::Value copy;
                copy.CopyFrom(record, allocator);
                tracks.PushBack(copy, allocator);
            }
            value.AddMember("Tracks", tracks, allocator);
            document.PushBack(value, allocator);
        }
        rapidjson::StringBuffer buffer;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
        document.Accept(writer);
        AlbumCollection collection;
        const auto loaded = collection.LoadAlbumsFromJSON({},
            std::string_view(buffer.GetString(), buffer.GetSize()));
        if (!loaded) {
            throw std::runtime_error("Could not decode current catalog records as album metadata.");
        }
        if (loaded->size() != grouped.size()) {
            throw std::runtime_error("Catalog album identity did not round-trip with the committed records.");
        }
        execute(database.handle, "COMMIT;");
        checkSqlite(database.Close(), database.handle, "Closing read-only catalog database");
        albums.assign(loaded->begin(), loaded->end());
        std::size_t albumIndex = 0;
        for (const auto& [key, record] : grouped) {
            (void)key;
            albums[albumIndex].catalogLibraryId = record.libraryUid;
            albums[albumIndex].catalogRelativePath = CommonUtils::path_from_utf8(record.relativePath);
            ++albumIndex;
        }
        return true;
    }
    catch (const std::exception& error) {
        spdlog::error("Cannot read shared catalog database '{}': {}",
            pathUtf8(databasePath), error.what());
        return false;
    }
}

bool CatalogDatabase::ListLibraries(const std::filesystem::path& databasePath,
    std::vector<CatalogLibraryInfo>& libraries, std::string_view storageKind)
{
    try {
        std::error_code ec;
        const auto absoluteDatabase = fs::absolute(databasePath, ec).lexically_normal();
        if (ec || absoluteDatabase.filename().empty()) {
            throw std::runtime_error("Cannot resolve catalog database path.");
        }
        std::string storageError;
        if (!PlatformUtils::IsLocalCatalogStorage(absoluteDatabase, storageKind, storageError)) {
            throw std::runtime_error(storageError);
        }
        if (!fs::exists(absoluteDatabase, ec)) {
            if (ec) throw std::runtime_error("Cannot inspect catalog database: " + ec.message());
            libraries.clear();
            return true;
        }
        if (!fs::is_regular_file(absoluteDatabase, ec) || ec) {
            throw std::runtime_error("Catalog database path is not a regular file.");
        }
        Database database;
        const auto databasePathUtf8 = pathUtf8(absoluteDatabase);
#ifdef _WIN32
        const int openResult = sqlite3_open_v2(databasePathUtf8.c_str(), &database.handle,
            SQLITE_OPEN_READONLY, "win32-longpath");
#else
        const int openResult = sqlite3_open_v2(databasePathUtf8.c_str(), &database.handle,
            SQLITE_OPEN_READONLY, nullptr);
#endif
        checkSqlite(openResult, database.handle, "Opening shared catalog database for inventory");
        checkSqlite(sqlite3_busy_timeout(database.handle, 5000), database.handle,
            "Setting catalog inventory busy timeout");
        if (!hasCatalogVersion(database.handle)) {
            throw std::runtime_error("The catalog database has an unsupported schema version.");
        }
        validateSchema(database.handle);
        execute(database.handle, "PRAGMA query_only=ON;");
        execute(database.handle, "BEGIN;");
        auto query = prepare(database.handle, R"sql(
SELECT l.library_uid,l.name,l.current_root,l.profile,l.scope_kind,l.lifecycle_state,l.generation,
       r.run_id,r.status,r.committed_utc,
       (SELECT COUNT(*) FROM current_albums WHERE library_id=l.id),
       (SELECT COUNT(*) FROM current_files WHERE library_id=l.id),
       recent.run_id,recent.scope_kind,recent.committed_utc,recent.profile
FROM libraries l
LEFT JOIN catalog_runs r ON r.run_id=(
    SELECT run_id FROM catalog_runs WHERE library_id=l.id AND scope_kind='full'
    ORDER BY started_utc DESC,run_id DESC LIMIT 1
)
LEFT JOIN catalog_runs recent ON recent.run_id=(
    SELECT run_id FROM catalog_runs WHERE library_id=l.id AND status='committed'
    ORDER BY committed_utc DESC,rowid DESC LIMIT 1
)
ORDER BY l.name,l.library_uid;
)sql");
        std::vector<CatalogLibraryInfo> result;
        for (;;) {
            const int step = sqlite3_step(query.handle);
            if (step == SQLITE_DONE) break;
            if (step != SQLITE_ROW) checkSqlite(step, database.handle, "Reading catalog library inventory");
            const auto text = [&](int index, const char* field) {
                const auto* value = sqlite3_column_text(query.handle, index);
                if (value == nullptr) {
                    if (sqlite3_column_type(query.handle, index) == SQLITE_NULL) return std::string{};
                    throw std::runtime_error(std::string("Catalog library inventory has invalid ") + field + ".");
                }
                return std::string(reinterpret_cast<const char*>(value),
                    static_cast<std::size_t>(sqlite3_column_bytes(query.handle, index)));
            };
            CatalogLibraryInfo library;
            library.libraryUid = text(0, "library UID");
            library.name = text(1, "name");
            library.currentRoot = CommonUtils::path_from_utf8(text(2, "root"));
            library.profile = text(3, "profile");
            library.scope = text(4, "scope");
            library.lifecycleState = text(5, "lifecycle state");
            library.generation = static_cast<std::uint64_t>(sqlite3_column_int64(query.handle, 6));
            library.latestFullRunId = text(7, "run ID");
            library.latestFullRunStatus = text(8, "run status");
            library.latestFullRunUtc = text(9, "run timestamp");
            if (sqlite3_column_type(query.handle, 10) != SQLITE_NULL)
                library.albumCount = static_cast<std::uint64_t>(sqlite3_column_int64(query.handle, 10));
            if (sqlite3_column_type(query.handle, 11) != SQLITE_NULL)
                library.fileCount = static_cast<std::uint64_t>(sqlite3_column_int64(query.handle, 11));
            library.latestRunId = text(12, "latest committed run ID");
            library.latestRunScope = text(13, "latest committed run scope");
            library.latestRunUtc = text(14, "latest committed run timestamp");
            library.latestRunProfile = text(15, "latest committed run profile");
            result.push_back(std::move(library));
        }
        query = Statement{};
        execute(database.handle, "COMMIT;");
        checkSqlite(database.Close(), database.handle, "Closing read-only catalog inventory");
        libraries = std::move(result);
        return true;
    }
    catch (const std::exception& error) {
        spdlog::error("Cannot list shared catalog libraries '{}': {}",
            pathUtf8(databasePath), error.what());
        return false;
    }
}

namespace {
void openCatalogForWrite(Database& database, const fs::path& databasePath, std::string_view storageKind,
    std::string_view purpose)
{
    const auto file = fs::canonical(databasePath);
    std::string error;
    if (!PlatformUtils::IsLocalCatalogStorage(file, storageKind, error)) throw std::runtime_error(error);
    const auto path = pathUtf8(file);
#ifdef _WIN32
    const auto* vfs = "win32-longpath";
#else
    const char* vfs = nullptr;
#endif
    checkSqlite(sqlite3_open_v2(path.c_str(), &database.handle, SQLITE_OPEN_READWRITE, vfs),
        database.handle, purpose);
    checkSqlite(sqlite3_busy_timeout(database.handle, 5000), database.handle, "Setting catalog busy timeout");
    if (!hasCatalogVersion(database.handle)) {
        throw std::runtime_error("The catalog database has an unsupported schema version.");
    }
    validateSchema(database.handle);
    execute(database.handle, "PRAGMA foreign_keys=ON;");
    execute(database.handle, "PRAGMA synchronous=FULL;");
}

std::string columnText(sqlite3_stmt* statement, int column)
{
    const auto* value = reinterpret_cast<const char*>(sqlite3_column_text(statement, column));
    return value == nullptr ? std::string{} :
        std::string(value, static_cast<std::size_t>(sqlite3_column_bytes(statement, column)));
}

std::uintmax_t fileSizeOrZero(const fs::path& path)
{
    std::error_code error;
    const auto size = fs::file_size(path, error);
    return error ? 0 : size;
}

std::string libraryFilterSql(std::size_t count)
{
    if (count == 0) return " l.lifecycle_state='active' ";
    std::string sql = " l.lifecycle_state='active' AND l.library_uid IN (";
    for (std::size_t index = 0; index < count; ++index) sql += index == 0 ? "?" : ",?";
    return sql + ") ";
}

void bindLibraryFilter(sqlite3* db, sqlite3_stmt* statement, const std::vector<std::string>& libraryUids)
{
    for (std::size_t index = 0; index < libraryUids.size(); ++index) {
        bindText(db, statement, static_cast<int>(index + 1), libraryUids[index]);
    }
}

constexpr const char* kPrunableRunsSql = R"sql(
SELECT r.run_id FROM catalog_runs r WHERE r.library_id=?1
AND r.run_id NOT IN (SELECT run_id FROM catalog_runs WHERE library_id=?1 AND scope_kind='full'
                     ORDER BY started_utc DESC,run_id DESC LIMIT 1)
AND r.run_id NOT IN (SELECT run_id FROM catalog_runs WHERE library_id=?1 AND status='committed'
                     ORDER BY committed_utc DESC,rowid DESC LIMIT 1)
AND NOT EXISTS (SELECT 1 FROM albums a WHERE a.library_id=?1 AND
     (a.first_seen_run=r.run_id OR a.last_seen_run=r.run_id OR a.removed_run=r.run_id))
AND NOT EXISTS (SELECT 1 FROM files f WHERE f.library_id=?1 AND
     (f.first_seen_run=r.run_id OR f.last_seen_run=r.run_id OR f.removed_run=r.run_id))
)sql";
}

bool CatalogDatabase::ReadDatabaseInfo(const fs::path& databasePath, CatalogDatabaseInfo& info,
    std::string_view storageKind)
{
    try {
        CatalogDatabaseInfo result;
        if (catalogDatabaseMissing(databasePath)) {
            result.exists = false;
            info = std::move(result);
            return true;
        }
        const auto file = fs::canonical(databasePath);
        result.fileBytes = fileSizeOrZero(file);
        auto wal = file;
        wal += "-wal";
        result.walBytes = fileSizeOrZero(wal);
        Database database;
        openCatalogSnapshot(database, file, storageKind);
        execute(database.handle, "BEGIN;");
        if (!hasCatalogVersion(database.handle)) {
            throw std::runtime_error("The catalog database has an unsupported schema version.");
        }
        validateSchema(database.handle);
        result.pageSize = pragmaInteger(database.handle, "PRAGMA page_size;");
        result.pageCount = pragmaInteger(database.handle, "PRAGMA page_count;");
        result.freelistCount = pragmaInteger(database.handle, "PRAGMA freelist_count;");
        {
            auto mode = prepare(database.handle, "PRAGMA journal_mode;");
            if (sqlite3_step(mode.handle) == SQLITE_ROW) result.journalMode = columnText(mode.handle, 0);
        }
        {
            auto meta = prepare(database.handle,
                "SELECT key,value FROM catalog_meta WHERE key IN ('schema_version','created_utc','sqlite_version');");
            int step;
            while ((step = sqlite3_step(meta.handle)) == SQLITE_ROW) {
                const auto key = columnText(meta.handle, 0);
                auto value = columnText(meta.handle, 1);
                if (key == "schema_version") result.schemaVersion = std::move(value);
                else if (key == "created_utc") result.createdUtc = std::move(value);
                else result.sqliteVersion = std::move(value);
            }
            if (step != SQLITE_DONE) checkSqlite(step, database.handle, "Reading catalog metadata");
        }
        const auto count = [&](const char* sql) {
            return static_cast<std::uint64_t>(pragmaInteger(database.handle, sql));
        };
        result.activeLibraries = count("SELECT COUNT(*) FROM libraries WHERE lifecycle_state='active';");
        result.forgottenLibraries = count("SELECT COUNT(*) FROM libraries WHERE lifecycle_state!='active';");
        result.runs = count("SELECT COUNT(*) FROM catalog_runs;");
        result.currentAlbums = count("SELECT COUNT(*) FROM current_albums;");
        result.currentFiles = count("SELECT COUNT(*) FROM current_files;");
        result.removedFiles = count("SELECT COUNT(*) FROM files WHERE removed_run IS NOT NULL;");
        result.removedAlbums = count("SELECT COUNT(*) FROM albums WHERE removed_run IS NOT NULL;");
        execute(database.handle, "COMMIT;");
        info = std::move(result);
        return true;
    }
    catch (const std::exception& error) {
        spdlog::error("Cannot read catalog database information: {}", error.what());
        return false;
    }
}

bool CatalogDatabase::ReadStatistics(const fs::path& databasePath, const std::vector<std::string>& libraryUids,
    CatalogStatistics& statistics, std::string_view storageKind)
{
    try {
        CatalogStatistics result;
        if (catalogDatabaseMissing(databasePath)) {
            statistics = std::move(result);
            return true;
        }
        Database database;
        openCatalogSnapshot(database, databasePath, storageKind);
        execute(database.handle, "BEGIN;");
        if (!hasCatalogVersion(database.handle)) {
            throw std::runtime_error("The catalog database has an unsupported schema version.");
        }
        validateSchema(database.handle);
        const auto filter = libraryFilterSql(libraryUids.size());
        const std::string scopedFiles =
            "FROM current_files f JOIN libraries l ON l.id=f.library_id WHERE" + filter;
        {
            auto totals = prepare(database.handle, ("SELECT COUNT(*),COALESCE(SUM(f.size_bytes),0),"
                "COALESCE(SUM(f.duration_seconds),0),COUNT(DISTINCT f.album_id) " + scopedFiles + ";").c_str());
            bindLibraryFilter(database.handle, totals.handle, libraryUids);
            if (sqlite3_step(totals.handle) != SQLITE_ROW) {
                checkSqlite(sqlite3_errcode(database.handle), database.handle, "Reading catalog totals");
            }
            result.files = static_cast<std::uint64_t>(sqlite3_column_int64(totals.handle, 0));
            result.totalBytes = static_cast<std::uint64_t>(sqlite3_column_int64(totals.handle, 1));
            result.totalDurationSeconds = sqlite3_column_double(totals.handle, 2);
            result.albums = static_cast<std::uint64_t>(sqlite3_column_int64(totals.handle, 3));
        }
        const auto group = [&](const std::string& expression, std::map<std::string, std::uint64_t>& target) {
            auto query = prepare(database.handle, ("SELECT COALESCE(CAST(" + expression + " AS TEXT),'unknown'),"
                "COUNT(*) " + scopedFiles + " GROUP BY 1;").c_str());
            bindLibraryFilter(database.handle, query.handle, libraryUids);
            int step;
            while ((step = sqlite3_step(query.handle)) == SQLITE_ROW) {
                target[columnText(query.handle, 0)] += static_cast<std::uint64_t>(sqlite3_column_int64(query.handle, 1));
            }
            if (step != SQLITE_DONE) checkSqlite(step, database.handle, "Reading catalog statistics");
        };
        group("f.format", result.formats);
        group("f.sample_rate_hz", result.sampleRates);
        group("f.declared_bits_per_sample", result.bitDepths);
        group("f.channels", result.channels);
        for (const char* field : { "title", "album", "artists", "albumArtists", "trackNumber", "date", "genre" }) {
            auto query = prepare(database.handle, ("SELECT COUNT(*) " + scopedFiles +
                "AND NOT EXISTS (SELECT 1 FROM tags t WHERE t.file_id=f.id AND t.field=? AND TRIM(t.value)!='');").c_str());
            bindLibraryFilter(database.handle, query.handle, libraryUids);
            bindText(database.handle, query.handle, static_cast<int>(libraryUids.size() + 1), field);
            if (sqlite3_step(query.handle) != SQLITE_ROW) {
                checkSqlite(sqlite3_errcode(database.handle), database.handle, "Reading missing tag counts");
            }
            result.missingTags[field] = static_cast<std::uint64_t>(sqlite3_column_int64(query.handle, 0));
        }
        {
            auto query = prepare(database.handle, ("SELECT x.severity,x.code,COUNT(*) FROM findings x "
                "LEFT JOIN current_files f ON f.id=x.file_id LEFT JOIN current_albums a ON a.id=x.album_id "
                "JOIN libraries l ON l.id=COALESCE(f.library_id,a.library_id) WHERE" + filter +
                "GROUP BY x.severity,x.code;").c_str());
            bindLibraryFilter(database.handle, query.handle, libraryUids);
            int step;
            while ((step = sqlite3_step(query.handle)) == SQLITE_ROW) {
                const auto total = static_cast<std::uint64_t>(sqlite3_column_int64(query.handle, 2));
                result.findingSeverities[columnText(query.handle, 0)] += total;
                result.findingCodes[columnText(query.handle, 1)] += total;
            }
            if (step != SQLITE_DONE) checkSqlite(step, database.handle, "Reading catalog findings");
        }
        execute(database.handle, "COMMIT;");
        statistics = std::move(result);
        return true;
    }
    catch (const std::exception& error) {
        spdlog::error("Cannot read catalog statistics: {}", error.what());
        return false;
    }
}

bool CatalogDatabase::ReadCurrentFiles(const fs::path& databasePath, std::string_view libraryUid,
    std::vector<CatalogCurrentFile>& files, std::string_view storageKind)
{
    try {
        std::vector<CatalogCurrentFile> result;
        Database database;
        openCatalogSnapshot(database, databasePath, storageKind);
        execute(database.handle, "BEGIN;");
        validateSchema(database.handle);
        auto query = prepare(database.handle, "SELECT l.library_uid,f.relative_path FROM current_files f "
            "JOIN libraries l ON l.id=f.library_id WHERE l.library_uid=? AND l.lifecycle_state='active' "
            "ORDER BY f.relative_path;");
        bindText(database.handle, query.handle, 1, libraryUid);
        int step;
        while ((step = sqlite3_step(query.handle)) == SQLITE_ROW) {
            result.push_back({ columnText(query.handle, 0), columnText(query.handle, 1) });
        }
        if (step != SQLITE_DONE) checkSqlite(step, database.handle, "Reading current catalog files");
        query = Statement{};
        execute(database.handle, "COMMIT;");
        files = std::move(result);
        return true;
    }
    catch (const std::exception& error) {
        spdlog::error("Cannot read current catalog files: {}", error.what());
        return false;
    }
}

bool CatalogDatabase::ReadFailures(const fs::path& databasePath, const std::vector<std::string>& libraryUids,
    std::vector<CatalogFailureInfo>& failures, std::string_view storageKind)
{
    try {
        std::vector<CatalogFailureInfo> result;
        Database database;
        openCatalogSnapshot(database, databasePath, storageKind);
        execute(database.handle, "BEGIN;");
        validateSchema(database.handle);
        if (tableExists(database.handle, "catalog_failures")) {
            auto query = prepare(database.handle, R"sql(
SELECT l.library_uid,l.name,x.relative_path,x.album_path,x.stage,x.code,x.message,x.run_id,
       x.first_failed_utc,x.last_failed_utc,x.attempts,
       EXISTS(SELECT 1 FROM current_files f WHERE f.library_id=x.library_id AND f.relative_path=x.relative_path)
FROM catalog_failures x JOIN libraries l ON l.id=x.library_id
WHERE l.lifecycle_state='active'
ORDER BY l.name,l.library_uid,x.relative_path;
)sql");
            int step;
            while ((step = sqlite3_step(query.handle)) == SQLITE_ROW) {
                auto uid = columnText(query.handle, 0);
                if (!libraryUids.empty() && std::ranges::find(libraryUids, uid) == libraryUids.end()) continue;
                CatalogFailureInfo info;
                info.libraryUid = std::move(uid);
                info.libraryName = columnText(query.handle, 1);
                info.relativePath = columnText(query.handle, 2);
                info.albumRelativePath = columnText(query.handle, 3);
                info.stage = columnText(query.handle, 4);
                info.code = columnText(query.handle, 5);
                info.message = columnText(query.handle, 6);
                info.runId = columnText(query.handle, 7);
                info.firstFailedUtc = columnText(query.handle, 8);
                info.lastFailedUtc = columnText(query.handle, 9);
                info.attempts = static_cast<std::uint64_t>(sqlite3_column_int64(query.handle, 10));
                info.hasPreviousRecord = sqlite3_column_int(query.handle, 11) != 0;
                result.push_back(std::move(info));
            }
            if (step != SQLITE_DONE) checkSqlite(step, database.handle, "Reading catalog failures");
        }
        execute(database.handle, "COMMIT;");
        failures = std::move(result);
        return true;
    }
    catch (const std::exception& error) {
        spdlog::error("Cannot read catalog failures: {}", error.what());
        return false;
    }
}

bool CatalogDatabase::PruneLibrary(const fs::path& databasePath, const CatalogLibraryInfo& library, bool preview,
    CatalogPruneSummary& summary, std::string_view storageKind)
{
    try {
        Database database;
        openCatalogForWrite(database, databasePath, storageKind, "Opening catalog for pruning");
        execute(database.handle, "BEGIN IMMEDIATE;");
        std::int64_t libraryId = 0;
        {
            auto lookup = prepare(database.handle,
                "SELECT id FROM libraries WHERE library_uid=? AND generation=? AND current_root=?;");
            bindText(database.handle, lookup.handle, 1, library.libraryUid);
            checkSqlite(sqlite3_bind_int64(lookup.handle, 2, static_cast<sqlite3_int64>(library.generation)),
                database.handle, "Binding selected catalog generation");
            bindText(database.handle, lookup.handle, 3, pathUtf8(library.currentRoot));
            if (sqlite3_step(lookup.handle) != SQLITE_ROW) {
                throw std::runtime_error("The catalog changed after selection; refresh and try again.");
            }
            libraryId = sqlite3_column_int64(lookup.handle, 0);
        }
        const auto runStatement = [&](const char* sql, const char* operation) {
            auto statement = prepare(database.handle, sql);
            checkSqlite(sqlite3_bind_int64(statement.handle, 1, libraryId), database.handle, operation);
            stepDone(database.handle, statement.handle, operation);
            return static_cast<std::uint64_t>(sqlite3_changes(database.handle));
        };
        CatalogPruneSummary result;
        result.files = runStatement("DELETE FROM files WHERE library_id=?1 AND removed_run IS NOT NULL;",
            "Pruning removed catalog files");
        result.albums = runStatement("DELETE FROM albums WHERE library_id=?1 AND removed_run IS NOT NULL "
            "AND NOT EXISTS (SELECT 1 FROM files f WHERE f.album_id=albums.id);", "Pruning removed catalog albums");
        result.runs = runStatement((std::string("DELETE FROM catalog_runs WHERE run_id IN (") + kPrunableRunsSql +
            ");").c_str(), "Pruning unreferenced catalog runs");
        result.generation = library.generation;
        const bool changed = result.files + result.albums + result.runs > 0;
        if (preview || !changed) {
            execute(database.handle, "ROLLBACK;");
            summary = result;
            return true;
        }
        auto update = prepare(database.handle,
            "UPDATE libraries SET generation=generation+1,updated_utc=? WHERE id=? AND generation=?;");
        bindText(database.handle, update.handle, 1, utcNow());
        checkSqlite(sqlite3_bind_int64(update.handle, 2, libraryId), database.handle, "Binding catalog library");
        checkSqlite(sqlite3_bind_int64(update.handle, 3, static_cast<sqlite3_int64>(library.generation)),
            database.handle, "Binding catalog generation");
        stepDone(database.handle, update.handle, "Advancing catalog generation");
        if (sqlite3_changes(database.handle) != 1) {
            throw std::runtime_error("The catalog changed after selection; refresh and try again.");
        }
        if (pragmaInteger(database.handle, "SELECT COUNT(*) FROM pragma_foreign_key_check;") != 0) {
            throw std::runtime_error("Pruning would leave invalid foreign keys.");
        }
        validateCatalogContract(database.handle);
        execute(database.handle, "COMMIT;");
        result.generation = library.generation + 1;
        summary = result;
        return true;
    }
    catch (const std::exception& error) {
        spdlog::error("Cannot prune catalog '{}': {}", library.name, error.what());
        return false;
    }
}

bool CatalogDatabase::Optimize(const fs::path& databasePath, std::string_view storageKind)
{
    try {
        Database database;
        openCatalogForWrite(database, databasePath, storageKind, "Opening catalog for optimization");
        execute(database.handle, "ANALYZE;");
        execute(database.handle, "PRAGMA optimize;");
        execute(database.handle, "VACUUM;");
        execute(database.handle, "PRAGMA wal_checkpoint(TRUNCATE);");
        checkSqlite(database.Close(), database.handle, "Closing optimized catalog");
        return Validate(databasePath, storageKind);
    }
    catch (const std::exception& error) {
        spdlog::error("Cannot optimize catalog database: {}", error.what());
        return false;
    }
}

bool CatalogDatabase::RestoreFromBackup(const fs::path& databasePath, const fs::path& candidate,
    std::string_view storageKind)
{
    fs::path staged;
    try {
        const auto live = fs::canonical(databasePath);
        const auto source = fs::canonical(candidate);
        if (samePath(live, source)) throw std::runtime_error("The backup is the live catalog database.");
        if (!Validate(source, "auto")) throw std::runtime_error("The selected backup is not a valid catalog.");
        fs::path stagedName{ "." };
        stagedName += live.filename();
        stagedName += ".restore-" + newScanId() + ".tmp";
        staged = live.parent_path() / stagedName;
        if (!Backup(source, staged, "auto")) throw std::runtime_error("Cannot stage the selected backup.");
        {
            Database database;
            openCatalogForWrite(database, live, storageKind, "Opening catalog for restore");
            execute(database.handle, "PRAGMA wal_checkpoint(TRUNCATE);");
            auto mode = prepare(database.handle, "PRAGMA journal_mode=DELETE;");
            if (sqlite3_step(mode.handle) != SQLITE_ROW || columnText(mode.handle, 0) != "delete") {
                throw std::runtime_error("The catalog is in use; close other programs using it and try again.");
            }
            mode = Statement{};
            checkSqlite(database.Close(), database.handle, "Closing catalog before restore");
        }
        for (const char* suffix : { "-wal", "-shm", "-journal" }) {
            auto sidecar = live;
            sidecar += suffix;
            if (fs::symlink_status(sidecar).type() != fs::file_type::not_found) {
                throw std::runtime_error("The catalog still has an open journal; close other programs and try again.");
            }
        }
        fs::rename(staged, live);
        staged.clear();
        return Validate(live, storageKind);
    }
    catch (const std::exception& error) {
        if (!staged.empty()) {
            std::error_code ignored;
            fs::remove(staged, ignored);
        }
        spdlog::error("Cannot restore catalog database: {}", error.what());
        return false;
    }
}
