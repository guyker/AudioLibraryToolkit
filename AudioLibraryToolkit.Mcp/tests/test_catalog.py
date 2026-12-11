from contextlib import closing
import json
import os
from pathlib import Path
import sqlite3
import tempfile
import unittest

from audio_library_mcp.catalog import Catalog


ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / "AudioLibraryToolkit" / "src" / "catalog" / "CatalogDatabase.cpp"


def create_catalog(path: Path, version: int = 3) -> None:
    source = SOURCE.read_text(encoding="utf-8")
    schema = source.split("void createSchema(sqlite3* db)", 1)[1].split('R"sql(', 1)[1].split(')sql"', 1)[0]
    with closing(sqlite3.connect(path)) as db, db:
        db.executescript(schema)
        db.execute("PRAGMA user_version=3")
        if version == 4:
            migration = source.split("void upgradeScopedRuns(sqlite3* db)", 1)[1]
            migration = migration.split('R"sql(', 1)[1].split(')sql"', 1)[0]
            db.executescript(migration)
        db.executemany(
            "INSERT INTO libraries(id,library_uid,name,current_root,profile,scope_kind,lifecycle_state,"
            "created_utc,updated_utc,generation) VALUES(?,?,?,?,'standard','full',?,'2026','2026',1)",
            [(1, "active", "Active", "C:/private/active", "active"),
             (2, "forgotten", "Forgotten", "C:/private/forgotten", "forgotten")])
        db.executemany(
            "INSERT INTO catalog_runs(run_id,library_id,profile,scope_kind,status,extraction_fingerprint,"
            "started_utc,committed_utc) VALUES(?,?,'standard','full','committed','','2026','2026')",
            [("run1", 1), ("run2", 2)])
        db.executemany(
            "INSERT INTO albums(id,library_id,relative_path,album_path,folder,first_seen_run,last_seen_run,"
            "removed_run,excluded_by_config) VALUES(?,?,?,?,?,?,?,?,?)",
            [(1, 1, "Album", "C:/private/active/Album", "Album", "run1", "run1", None, 0),
             (2, 1, "Removed", "C:/private/active/Removed", "Removed", "run1", "run1", "run1", 0),
             (3, 2, "Old", "C:/private/forgotten/Old", "Old", "run2", "run2", None, 0)])
        record = json.dumps({"extractionGroups": ["G1", "G2", "G3", "G5"]})
        db.executemany(
            "INSERT INTO files(id,library_id,album_id,relative_path,format,size_bytes,duration_seconds,"
            "sample_rate_hz,channels,support_tags,native_inventory_support,decode_support,chapter_support,"
            "analysis_status,scan_tier,scanned_utc,first_seen_run,last_seen_run,excluded_by_config,record_json)"
            " VALUES(?,?,?,?,?,?,?,?,?,'supported','partial','not_run','supported','not_run','catalog',"
            "'2026',?,?,?,?)",
            [(1, 1, 1, "Album/one.flac", "flac", 100, 12.5, 44100, 2, "run1", "run1", 0, record),
             (2, 1, 1, "Album/two.mp3", "mp3", 200, None, None, 2, "run1", "run1", 0, record),
             (3, 1, 2, "Removed/old.flac", "flac", 10, 10, 44100, 2, "run1", "run1", 0, record),
             (4, 2, 3, "Old/forgotten.flac", "flac", 10, 10, 44100, 2, "run2", "run2", 0, record),
             (5, 1, 1, "Album/excluded.flac", "flac", 10, 10, 44100, 2, "run1", "run1", 1, record)])
        db.executemany("INSERT INTO tags(file_id,field,value,ordinal) VALUES(?,?,?,?)", [
            (1, "title", "Song 100%", 0), (1, "artists", "First", 0),
            (1, "artists", "Second", 1), (1, "album", "An Album", 0),
            (1, "albumArtists", "Band", 0), (2, "title", " ", 0),
        ])
        db.execute("INSERT INTO measurements VALUES(1,'integrity','not_run','{}')")
        db.executemany(
            "INSERT INTO findings(file_id,album_id,code,severity,confidence,evidence) VALUES(?,?,?,?,?,?)",
            [(1, None, "TEST", "warning", "high", "file finding"),
             (None, 1, "ALBUM", "info", "low", "album finding"),
             (3, None, "OLD", "warning", "high", "removed")])


class CatalogTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.path = Path(self.temp.name) / "catalog.sqlite"
        create_catalog(self.path)
        self.catalog = Catalog(self.path)

    def tearDown(self):
        self.temp.cleanup()

    def test_inventory_and_current_scope(self):
        libraries = self.catalog.list_libraries()["items"]
        self.assertEqual([x["library_id"] for x in libraries], ["active"])
        self.assertEqual((libraries[0]["album_count"], libraries[0]["track_count"]), (1, 2))
        self.assertEqual(libraries[0]["latest_run_id"], "run1")
        self.assertNotIn("current_root", libraries[0])
        self.assertEqual(len(self.catalog.list_libraries(True)["items"]), 2)
        self.assertEqual(len(self.catalog.search_tracks()["items"]), 2)
        self.assertEqual(len(self.catalog.search_tracks(include_forgotten=True)["items"]), 3)
        history = self.catalog.search_tracks(include_noncurrent=True)["items"]
        self.assertEqual(len(history), 4)
        self.assertEqual(next(x for x in history if x["relative_path"] == "Removed/old.flac")
                         ["album_removed_run"], "run1")
        self.assertEqual(next(x for x in history if x["relative_path"] == "Album/excluded.flac")
                         ["excluded_by_config"], 1)

    def test_repeated_values_filters_and_literal_wildcards(self):
        track = self.catalog.search_tracks(artist="Second")["items"][0]
        self.assertEqual(track["tags"]["artists"], ["First", "Second"])
        self.assertEqual(len(self.catalog.search_tracks(title="100%")["items"]), 1)
        self.assertEqual(self.catalog.search_tracks(title="_")["items"], [])
        self.assertEqual(self.catalog.search_tracks(missing_tag="title")["items"][0]["relative_path"],
                         "Album/two.mp3")
        self.assertEqual(len(self.catalog.search_tracks(min_sample_rate_hz=44100, channels=2)["items"]), 1)
        self.assertEqual(self.catalog.search_tracks(min_sample_rate_hz=48000)["items"], [])
        with self.assertRaises(ValueError):
            self.catalog.search_tracks(min_sample_rate_hz=48000, max_sample_rate_hz=44100)
        self.assertEqual(len(self.catalog.search_albums(album="Album", artist="Band")["items"]), 1)

    def test_details_findings_and_unknowns(self):
        track = self.catalog.get_track("active", "Album/one.flac")
        self.assertEqual(track["tags"]["artists"], ["First", "Second"])
        self.assertEqual(track["extraction_groups"], ["G1", "G2", "G3", "G5"])
        self.assertEqual(track["measurements"][0]["status"], "not_run")
        self.assertEqual({x["code"] for x in self.catalog.list_findings()["items"]}, {"TEST", "ALBUM"})
        stats = self.catalog.catalog_statistics("sample_rate_hz")
        self.assertEqual(stats["totals"]["tracks_with_duration"], 1)
        self.assertIn(None, [x["value"] for x in stats["items"]])

    def test_pagination_and_input_validation(self):
        first = self.catalog.search_tracks(limit=1)
        self.assertEqual(first["next_offset"], 1)
        self.assertIsNone(self.catalog.search_tracks(limit=1, offset=1)["next_offset"])
        with self.assertRaises(ValueError):
            self.catalog.search_tracks(limit=0)
        with self.assertRaises(ValueError):
            self.catalog.catalog_statistics("format); DROP TABLE files;--")
        with self.assertRaises(ValueError):
            self.catalog.get_track("active", "not present")

    def test_long_relative_track_identity(self):
        relative_path = ("folder/" * 100) + "track.flac"
        with closing(sqlite3.connect(self.path)) as db, db:
            db.execute("UPDATE files SET relative_path=? WHERE id=1", (relative_path,))
        self.assertEqual(self.catalog.get_track("active", relative_path)["relative_path"], relative_path)

    def test_v4_and_old_v3_inventory_view(self):
        path = Path(self.temp.name) / "v4.sqlite"
        create_catalog(path, 4)
        with closing(sqlite3.connect(path)) as db, db:
            db.execute(
                "INSERT INTO catalog_runs(run_id,library_id,profile,scope_kind,status,extraction_fingerprint,"
                "started_utc,committed_utc,excluded_folders) "
                "VALUES('partial',1,'standard','partial','committed','','2027','2027','[]')")
        latest = Catalog(path).list_libraries()["items"][0]
        self.assertEqual((latest["latest_run_id"], latest["latest_run_scope"]), ("partial", "partial"))
        with closing(sqlite3.connect(self.path)) as db, db:
            db.execute("DROP VIEW library_status")
            db.execute("CREATE VIEW library_status AS SELECT library_uid FROM libraries")
        self.assertEqual(self.catalog.list_libraries()["items"][0]["latest_run_id"], "run1")

    def test_read_only_wal_and_invalid_database(self):
        with closing(sqlite3.connect(self.path)) as writer, writer:
            writer.execute("PRAGMA journal_mode=WAL")
            writer.execute("UPDATE files SET format='wav' WHERE id=1")
            writer.commit()
            self.assertEqual(len(self.catalog.search_tracks(format="wav")["items"]), 1)
            with self.catalog.snapshot() as reader:
                with self.assertRaises(sqlite3.OperationalError):
                    reader.execute("DELETE FROM files")
            writer.execute("UPDATE files SET format='opus' WHERE id=1")
            self.assertEqual(len(self.catalog.search_tracks(format="wav")["items"]), 1)
            writer.rollback()
        missing = Path(self.temp.name) / "missing.sqlite"
        with self.assertRaises(ValueError):
            Catalog(missing).list_libraries()
        self.assertFalse(missing.exists())
        with closing(sqlite3.connect(self.path)) as db, db:
            db.execute("PRAGMA user_version=5")
        with self.assertRaisesRegex(ValueError, "Unsupported catalog schema"):
            self.catalog.list_libraries()
        with closing(sqlite3.connect(self.path)) as db, db:
            db.execute("PRAGMA user_version=3")
            db.execute("DROP VIEW current_files")
        with self.assertRaisesRegex(ValueError, "missing required objects: current_files"):
            self.catalog.list_libraries()

    @unittest.skipUnless(os.name == "nt", "Windows long-path VFS")
    def test_windows_long_unicode_database_path(self):
        directory = Path(self.temp.name)
        for _ in range(5):
            directory /= "音楽" + "long" * 14
        os.makedirs("\\\\?\\" + str(directory))
        extended_path = Path("\\\\?\\" + str(directory / "catalog.sqlite"))
        create_catalog(extended_path)
        self.assertEqual(Catalog(directory / "catalog.sqlite").list_libraries()["items"][0]["library_id"], "active")


if __name__ == "__main__":
    unittest.main()
