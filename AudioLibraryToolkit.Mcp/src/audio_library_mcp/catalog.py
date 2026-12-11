"""Bounded, read-only queries against the toolkit's SQLite catalog."""

from contextlib import contextmanager
import json
import os
from pathlib import Path
import sqlite3
import time
from typing import Iterator, Literal


TagField = Literal["title", "album", "artists", "albumArtists", "trackNumber", "date", "genre"]
Statistic = Literal["format", "sample_rate_hz", "declared_bits_per_sample", "channels"]
TAG_FIELDS = {"title", "album", "artists", "albumArtists", "trackNumber", "date", "genre"}
STATISTICS = {"format", "sample_rate_hz", "declared_bits_per_sample", "channels"}
REQUIRED_OBJECTS = {
    "libraries": "table", "catalog_runs": "table", "albums": "table", "files": "table",
    "tags": "table", "measurements": "table", "findings": "table",
    "schema_docs": "table", "enum_docs": "table", "catalog_meta": "table",
    "current_files": "view", "current_albums": "view",
}
MAX_RESPONSE_BYTES = 256 * 1024
QUERY_SECONDS = 5


def _page(limit: int, offset: int) -> None:
    if not 1 <= limit <= 100:
        raise ValueError("limit must be between 1 and 100")
    if not 0 <= offset <= 100000:
        raise ValueError("offset must be between 0 and 100000")


def _text(value: str | None, name: str, max_length: int = 512) -> None:
    if value is not None and (not value.strip() or len(value) > max_length):
        raise ValueError(f"{name} must contain 1 to {max_length} characters")


def _result(value: dict) -> dict:
    if len(json.dumps(value, ensure_ascii=False).encode("utf-8")) > MAX_RESPONSE_BYTES:
        raise ValueError("Catalog result exceeds 256 KiB; narrow the query or reduce the page size")
    return value


def _rows(cursor: sqlite3.Cursor) -> list[dict]:
    return [dict(row) for row in cursor]


def _paged(rows: list[dict], limit: int, offset: int) -> dict:
    return _result({
        "items": rows[:limit],
        "next_offset": offset + limit if len(rows) > limit and offset + limit <= 100000 else None,
        "truncated": len(rows) > limit and offset + limit > 100000,
    })


def _scope(library_id: str | None, include_forgotten: bool) -> tuple[str, list]:
    _text(library_id, "library_id")
    conditions = []
    params: list = []
    if not include_forgotten:
        conditions.append("l.lifecycle_state = 'active'")
    if library_id is not None:
        conditions.append("l.library_uid = ?")
        params.append(library_id)
    return (" AND ".join(conditions) if conditions else "1=1", params)


def _contains(value: str) -> str:
    return "%" + value.replace("\\", "\\\\").replace("%", "\\%").replace("_", "\\_") + "%"


class Catalog:
    def __init__(self, path: str | Path):
        self.path = Path(path).expanduser().absolute()

    @contextmanager
    def snapshot(self) -> Iterator[sqlite3.Connection]:
        if not self.path.is_file():
            raise ValueError("Catalog database does not exist or is not a regular file")
        uri = self.path.as_uri() + "?mode=ro"
        if os.name == "nt":
            uri += "&vfs=win32-longpath"
        connection = sqlite3.connect(uri, uri=True, timeout=5)
        try:
            connection.row_factory = sqlite3.Row
            connection.execute("PRAGMA query_only=ON")
            connection.execute("PRAGMA trusted_schema=OFF")
            deadline = time.monotonic() + QUERY_SECONDS
            connection.set_progress_handler(lambda: int(time.monotonic() > deadline), 1000)
            connection.execute("BEGIN")
            version = connection.execute("PRAGMA user_version").fetchone()[0]
            if version not in (3, 4):
                raise ValueError(f"Unsupported catalog schema version: {version}; expected 3 or 4")
            objects = dict(connection.execute(
                "SELECT name, type FROM sqlite_schema WHERE type IN ('table','view')"
            ))
            missing = [name for name, kind in REQUIRED_OBJECTS.items() if objects.get(name) != kind]
            if missing:
                raise ValueError("Invalid catalog schema; missing required objects: " + ", ".join(missing))
            yield connection
        finally:
            connection.close()

    def list_libraries(self, include_forgotten: bool = False, limit: int = 50, offset: int = 0) -> dict:
        _page(limit, offset)
        scope, params = _scope(None, include_forgotten)
        with self.snapshot() as db:
            rows = _rows(db.execute(f"""
                SELECT l.library_uid AS library_id, l.name, l.lifecycle_state, l.generation,
                       l.updated_utc,
                       (SELECT COUNT(*) FROM current_albums a WHERE a.library_id=l.id) AS album_count,
                       (SELECT COUNT(*) FROM current_files f WHERE f.library_id=l.id) AS track_count,
                       r.run_id AS latest_run_id, r.scope_kind AS latest_run_scope,
                       r.committed_utc AS latest_run_utc, r.profile AS latest_run_profile
                FROM libraries l
                LEFT JOIN catalog_runs r ON r.run_id=(
                    SELECT run_id FROM catalog_runs WHERE library_id=l.id AND status='committed'
                    ORDER BY committed_utc DESC, rowid DESC LIMIT 1)
                WHERE {scope} ORDER BY l.name, l.library_uid LIMIT ? OFFSET ?
            """, [*params, limit + 1, offset]))
        return _paged(rows, limit, offset)

    def search_tracks(
        self, library_id: str | None = None, title: str | None = None,
        artist: str | None = None, album: str | None = None, format: str | None = None,
        missing_tag: TagField | None = None, min_sample_rate_hz: int | None = None,
        max_sample_rate_hz: int | None = None, channels: int | None = None,
        declared_bits_per_sample: int | None = None, include_forgotten: bool = False,
        include_noncurrent: bool = False,
        limit: int = 50, offset: int = 0,
    ) -> dict:
        _page(limit, offset)
        scope, params = _scope(library_id, include_forgotten)
        conditions = [scope]
        if not include_noncurrent:
            conditions.append("f.removed_run IS NULL AND f.excluded_by_config=0 "
                              "AND a.removed_run IS NULL AND a.excluded_by_config=0")
        for field, value in (("title", title), ("artists", artist), ("album", album)):
            _text(value, field)
            if value is not None:
                conditions.append("EXISTS (SELECT 1 FROM tags t WHERE t.file_id=f.id AND t.field=? "
                                  "AND t.value LIKE ? ESCAPE '\\')")
                params.extend((field, _contains(value)))
        _text(format, "format")
        if format is not None:
            conditions.append("f.format = ? COLLATE NOCASE")
            params.append(format)
        if (min_sample_rate_hz is not None and max_sample_rate_hz is not None
                and min_sample_rate_hz > max_sample_rate_hz):
            raise ValueError("min_sample_rate_hz cannot exceed max_sample_rate_hz")
        for column, operator, value in (
            ("sample_rate_hz", ">=", min_sample_rate_hz),
            ("sample_rate_hz", "<=", max_sample_rate_hz),
            ("channels", "=", channels),
            ("declared_bits_per_sample", "=", declared_bits_per_sample),
        ):
            if value is not None:
                if not 1 <= value <= 10000000:
                    raise ValueError(f"{column} filter must be between 1 and 10000000")
                conditions.append(f"f.{column} {operator} ?")
                params.append(value)
        if missing_tag is not None:
            if missing_tag not in TAG_FIELDS:
                raise ValueError("Unsupported missing_tag")
            conditions.append("NOT EXISTS (SELECT 1 FROM tags t WHERE t.file_id=f.id "
                              "AND t.field=? AND TRIM(t.value)!='')")
            params.append(missing_tag)
        with self.snapshot() as db:
            rows = _rows(db.execute(f"""
                SELECT l.library_uid AS library_id, l.name AS library_name, l.generation,
                       f.relative_path, f.format, f.duration_seconds, f.sample_rate_hz,
                       f.declared_bits_per_sample, f.channels, f.scan_tier, f.scanned_utc,
                       f.decode_support, f.analysis_status, f.removed_run,
                       f.excluded_by_config, a.removed_run AS album_removed_run,
                       a.excluded_by_config AS album_excluded_by_config
                FROM files f JOIN albums a ON a.id=f.album_id JOIN libraries l ON l.id=f.library_id
                WHERE {' AND '.join(conditions)}
                ORDER BY l.library_uid, f.relative_path LIMIT ? OFFSET ?
            """, [*params, limit + 1, offset]))
            for row in rows:
                row["tags"] = self._tags(db, row["library_id"], row["relative_path"],
                                         ("title", "artists", "album"))
        return _paged(rows, limit, offset)

    @staticmethod
    def _tags(db: sqlite3.Connection, library_id: str, relative_path: str,
              fields: tuple[str, ...] | None = None) -> dict:
        params: list = [library_id, relative_path]
        condition = ""
        if fields:
            condition = " AND t.field IN (" + ",".join("?" for _ in fields) + ")"
            params.extend(fields)
        rows = _rows(db.execute("""
            SELECT t.field,t.value FROM tags t JOIN files f ON f.id=t.file_id
            JOIN libraries l ON l.id=f.library_id
            WHERE l.library_uid=? AND f.relative_path=?""" + condition +
            " ORDER BY t.field,t.ordinal LIMIT 1001", params))
        if len(rows) > 1000:
            raise ValueError("Track has more than 1000 tag values; cannot return it safely")
        tags: dict[str, list[str]] = {}
        for row in rows:
            tags.setdefault(row["field"], []).append(row["value"])
        return tags

    def search_albums(
        self, library_id: str | None = None, album: str | None = None,
        artist: str | None = None, include_forgotten: bool = False,
        limit: int = 50, offset: int = 0,
    ) -> dict:
        _page(limit, offset)
        scope, params = _scope(library_id, include_forgotten)
        conditions = [scope]
        for field, value in (("album", album), ("albumArtists", artist)):
            _text(value, field)
            if value is not None:
                conditions.append("EXISTS (SELECT 1 FROM current_files f JOIN tags t ON t.file_id=f.id "
                                  "WHERE f.album_id=a.id AND t.field=? AND t.value LIKE ? ESCAPE '\\')")
                params.extend((field, _contains(value)))
        with self.snapshot() as db:
            rows = _rows(db.execute(f"""
                SELECT l.library_uid AS library_id, l.name AS library_name, l.generation,
                       a.relative_path, a.folder,
                       (SELECT COUNT(*) FROM current_files f WHERE f.album_id=a.id) AS track_count
                FROM current_albums a JOIN libraries l ON l.id=a.library_id
                WHERE {' AND '.join(conditions)}
                ORDER BY l.library_uid, a.relative_path LIMIT ? OFFSET ?
            """, [*params, limit + 1, offset]))
        return _paged(rows, limit, offset)

    def get_track(self, library_id: str, relative_path: str, include_forgotten: bool = False) -> dict:
        _text(library_id, "library_id")
        _text(relative_path, "relative_path", 32767)
        scope, params = _scope(library_id, include_forgotten)
        with self.snapshot() as db:
            row = db.execute(f"""
                SELECT f.id, l.library_uid AS library_id, l.name AS library_name, l.generation,
                       f.relative_path, f.format, f.size_bytes, f.duration_seconds, f.bit_rate_kbps,
                       f.sample_rate_hz, f.channels, f.declared_bits_per_sample, f.scan_tier,
                       f.decode_support, f.analysis_status, f.scanned_utc, f.record_json
                FROM current_files f JOIN libraries l ON l.id=f.library_id
                WHERE {scope} AND f.relative_path=?
            """, [*params, relative_path]).fetchone()
            if row is None:
                raise ValueError("Current track not found in the selected library")
            track = dict(row)
            file_id = track.pop("id")
            record = json.loads(track.pop("record_json"))
            track["extraction_groups"] = record.get("extractionGroups")
            track["tags"] = self._tags(db, library_id, relative_path)
            track["measurements"] = _rows(db.execute(
                "SELECT kind,status,json FROM measurements WHERE file_id=? ORDER BY kind LIMIT 101",
                (file_id,)))
            if len(track["measurements"]) > 100:
                raise ValueError("Track has too many measurements to return safely")
            for measurement in track["measurements"]:
                measurement["data"] = json.loads(measurement.pop("json"))
            track["findings"] = _rows(db.execute(
                "SELECT code,severity,confidence,evidence FROM findings WHERE file_id=? "
                "ORDER BY finding_id LIMIT 101", (file_id,)))
            if len(track["findings"]) > 100:
                raise ValueError("Track has too many findings to return safely; use list_findings")
        return _result(track)

    def catalog_statistics(
        self, group_by: Statistic = "format", library_id: str | None = None,
        include_forgotten: bool = False, limit: int = 50, offset: int = 0,
    ) -> dict:
        _page(limit, offset)
        if group_by not in STATISTICS:
            raise ValueError("Unsupported statistics dimension")
        scope, params = _scope(library_id, include_forgotten)
        with self.snapshot() as db:
            totals = dict(db.execute(f"""
                SELECT COUNT(*) AS tracks, COUNT(DISTINCT f.album_id) AS albums,
                       SUM(f.size_bytes) AS total_bytes, SUM(f.duration_seconds) AS known_duration_seconds,
                       COUNT(f.duration_seconds) AS tracks_with_duration
                FROM current_files f JOIN libraries l ON l.id=f.library_id WHERE {scope}
            """, params).fetchone())
            rows = _rows(db.execute(f"""
                SELECT f.{group_by} AS value, COUNT(*) AS tracks FROM current_files f
                JOIN libraries l ON l.id=f.library_id WHERE {scope}
                GROUP BY f.{group_by} ORDER BY tracks DESC, value LIMIT ? OFFSET ?
            """, [*params, limit + 1, offset]))
        page = _paged(rows, limit, offset)
        page.update({"group_by": group_by, "totals": totals})
        return _result(page)

    def list_findings(
        self, library_id: str | None = None, code: str | None = None,
        severity: Literal["error", "warning", "info"] | None = None,
        include_forgotten: bool = False, limit: int = 50, offset: int = 0,
    ) -> dict:
        _page(limit, offset)
        scope, params = _scope(library_id, include_forgotten)
        conditions = [scope]
        _text(code, "code")
        if code is not None:
            conditions.append("x.code=?")
            params.append(code)
        if severity is not None:
            if severity not in ("error", "warning", "info"):
                raise ValueError("Unsupported severity")
            conditions.append("x.severity=?")
            params.append(severity)
        with self.snapshot() as db:
            rows = _rows(db.execute(f"""
                SELECT l.library_uid AS library_id, l.name AS library_name, l.generation,
                       f.relative_path, a.relative_path AS album_relative_path,
                       x.code,x.severity,x.confidence,x.evidence
                FROM findings x
                LEFT JOIN current_files f ON f.id=x.file_id
                LEFT JOIN current_albums a ON a.id=x.album_id
                JOIN libraries l ON l.id=COALESCE(f.library_id,a.library_id)
                WHERE {' AND '.join(conditions)}
                ORDER BY l.library_uid, COALESCE(f.relative_path,a.relative_path), x.finding_id
                LIMIT ? OFFSET ?
            """, [*params, limit + 1, offset]))
        return _paged(rows, limit, offset)
