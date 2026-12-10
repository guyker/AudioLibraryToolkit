"""Generated-fixture integration tests; requires a built converter and FFmpeg/ffprobe."""

import argparse
import base64
import csv
from contextlib import closing, contextmanager
import hashlib
import json
import os
import queue
import re
from pathlib import Path
import struct
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import time
import threading
import unittest
import uuid
import zlib
from unittest import mock

DEFAULT_MP3_SETTINGS = "\n\n\n"
DEFAULT_SCAN_SETTINGS = "\n"
MENU_CONVERT_FLAC = "1\n1\n\n"
MENU_CONVERT_MP3 = "1\n2\n" + DEFAULT_MP3_SETTINGS


def run(*args, cwd=None, env=None):
    return subprocess.run([str(arg) for arg in args], capture_output=True, text=True,
                          encoding="utf-8", errors="replace", cwd=cwd, env=env)


def checked(*args):
    result = run(*args)
    if result.returncode:
        raise AssertionError(f"{args}\n{result.stdout}\n{result.stderr}")
    return result

def refresh_manifest_batch(directory, json_file):
    manifest_path = directory / "scan-manifest.json"
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    batch = next(item for item in manifest["batches"] if item["file"] == json_file.name)
    content = json_file.read_bytes()
    batch["sizeBytes"] = len(content)
    batch["sha256"] = hashlib.sha256(content).hexdigest()
    manifest_path.write_text(json.dumps(manifest), encoding="utf-8")


@contextmanager
def deny_delete(path, share=3):
    import ctypes
    from ctypes import wintypes
    create = ctypes.windll.kernel32.CreateFileW
    create.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.LPVOID,
                       wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
    create.restype = wintypes.HANDLE
    close = ctypes.windll.kernel32.CloseHandle
    close.argtypes = [wintypes.HANDLE]
    handle = create(str(path), 0x80000000, share, None, 3, 0, None)
    if handle == wintypes.HANDLE(-1).value:
        raise ctypes.WinError()
    try:
        yield
    finally:
        close(handle)


def blocks(data):
    assert data[:4] == b"fLaC"
    offset = 4
    result = []
    while True:
        flags = data[offset]
        size = int.from_bytes(data[offset + 1:offset + 4], "big")
        result.append((flags & 127, data[offset + 4:offset + 4 + size]))
        offset += 4 + size
        if flags & 128:
            return result, offset


def vorbis_comments(path):
    for kind, payload in blocks(Path(path).read_bytes())[0]:
        if kind != 4:
            continue
        offset = 4 + int.from_bytes(payload[:4], "little")
        count = int.from_bytes(payload[offset:offset + 4], "little")
        offset += 4
        comments = []
        for _ in range(count):
            size = int.from_bytes(payload[offset:offset + 4], "little")
            comments.append(payload[offset + 4:offset + 4 + size].decode("utf-8"))
            offset += 4 + size
        return [tuple(comment.split("=", 1)) for comment in comments], payload[4:4 + int.from_bytes(payload[:4], "little")].decode("utf-8")
    return [], ""


def add_vorbis_comments(data, comments):
    metadata, audio_offset = blocks(data)
    for index, (kind, payload) in enumerate(metadata):
        if kind != 4:
            continue
        vendor_size = int.from_bytes(payload[:4], "little")
        count_offset = 4 + vendor_size
        count = int.from_bytes(payload[count_offset:count_offset + 4], "little")
        additions = [comment.encode("utf-8") for comment in comments]
        updated = (payload[:count_offset] + struct.pack("<I", count + len(additions)) +
                   payload[count_offset + 4:] +
                   b"".join(struct.pack("<I", len(comment)) + comment for comment in additions))
        metadata[index] = (kind, updated)
        prefix = b"fLaC" + b"".join(
            bytes([kind | (128 if item == len(metadata) - 1 else 0)]) +
            len(value).to_bytes(3, "big") + value
            for item, (kind, value) in enumerate(metadata))
        return prefix + data[audio_offset:]
    raise AssertionError("Fixture has no Vorbis comment block")

def vorbis_comment_payload(vendor, comments):
    vendor = vendor.encode("utf-8")
    return (struct.pack("<I", len(vendor)) + vendor + struct.pack("<I", len(comments)) +
            b"".join(struct.pack("<I", len(comment)) + comment for comment in comments))


def replace_vorbis_comment_blocks(data, payloads):
    metadata, audio_offset = blocks(data)
    insertion = next((index for index, (kind, _) in enumerate(metadata) if kind == 4), len(metadata))
    metadata = [(kind, payload) for kind, payload in metadata if kind != 4]
    metadata[insertion:insertion] = [(4, payload) for payload in payloads]
    prefix = b"fLaC" + b"".join(
        bytes([kind | (128 if index == len(metadata) - 1 else 0)]) +
        len(payload).to_bytes(3, "big") + payload
        for index, (kind, payload) in enumerate(metadata))
    return prefix + data[audio_offset:]


def parse_vorbis_comments(payload):
    vendor_size = int.from_bytes(payload[:4], "little")
    offset = 4 + vendor_size
    count = int.from_bytes(payload[offset:offset + 4], "little")
    offset += 4
    comments = []
    for _ in range(count):
        size = int.from_bytes(payload[offset:offset + 4], "little")
        offset += 4
        comments.append(payload[offset:offset + size].decode("utf-8"))
        offset += size
    return comments


def png_descriptor(image):
    width, height, bits, color_type = struct.unpack(">IIBB", image[16:26])
    return width, height, bits * {0: 1, 2: 3, 4: 2, 6: 4}[color_type]


def picture(image, kind, description, mime=b"image/png", descriptor=(1, 1, 24)):
    description = description.encode("utf-8")
    width, height, depth = descriptor or png_descriptor(image)
    return (struct.pack(">II", kind, len(mime)) + mime +
            struct.pack(">I", len(description)) + description +
            struct.pack(">IIIII", width, height, depth, 0, len(image)) + image)


def id3_frames(data):
    assert data[:4] == b"ID3\x04"
    synchsafe = lambda value: sum(byte << shift for byte, shift in zip(value, (21, 14, 7, 0)))
    end = 10 + synchsafe(data[6:10])
    offset = 10
    result = []
    while offset + 10 <= end and data[offset] != 0:
        size = synchsafe(data[offset + 4:offset + 8])
        result.append((data[offset:offset + 4], data[offset + 10:offset + 10 + size]))
        offset += 10 + size
    return result


def id3v23(frames, padding=0):
    body = b"".join(frame_id + struct.pack(">IH", len(data), 0) + data for frame_id, data in frames)
    body += bytes(padding)
    size = len(body)
    return b"ID3\x03\x00\x00" + bytes((size >> shift) & 127 for shift in (21, 14, 7, 0)) + body


def parse_id3v23(data):
    assert data[:4] == b"ID3\x03"
    end = 10 + sum(byte << shift for byte, shift in zip(data[6:10], (21, 14, 7, 0)))
    offset, frames = 10, []
    while offset + 10 <= end and data[offset] != 0:
        size = int.from_bytes(data[offset + 4:offset + 8], "big")
        frames.append((data[offset:offset + 4], data[offset + 10:offset + 10 + size]))
        offset += 10 + size
    return frames, end


def id3v1(title=b"", artist=b"", album=b"", genre=0xff):
    field = lambda value, size: value.ljust(size, b"\0")
    return b"TAG" + field(title, 30) + field(artist, 30) + field(album, 30) + bytes(34) + bytes([genre])


class ConversionTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temporary = tempfile.TemporaryDirectory(prefix="afc-mp3-tests-")
        cls.root = Path(cls.temporary.name)
        if os.name == "nt":
            isolated = {"LOCALAPPDATA": str(cls.root / "local-app-data")}
            default_config_dir = Path(isolated["LOCALAPPDATA"]) / "AudioLibraryToolkit" / "v1"
        elif sys.platform == "darwin":
            isolated = {"HOME": str(cls.root / "home"), "XDG_STATE_HOME": str(cls.root / "state-home")}
            default_config_dir = Path(isolated["HOME"]) / "Library" / "Application Support" / "AudioLibraryToolkit" / "v1"
        else:
            isolated = {"XDG_CONFIG_HOME": str(cls.root / "config-home"),
                        "XDG_STATE_HOME": str(cls.root / "state-home")}
            default_config_dir = Path(isolated["XDG_CONFIG_HOME"]) / "AudioLibraryToolkit" / "v1"
        cls.environment = mock.patch.dict(os.environ, isolated)
        cls.environment.start()
        default_config_dir.mkdir(parents=True)
        (default_config_dir / "config.json").write_text("{}", encoding="utf-8")
        cls.config = cls.root / "config.json"
        cls.config.write_text(json.dumps({
            "FLACSettings": {"ffmpeg_exe_name": str(ARGS.ffmpeg)},
            "LogLevel": 2,
            "MetadataSidecars": {
                "Format": "binary",
                "ConvertToFlac": "required",
                "ConvertToMp3": "required",
                "ConvertToOpus": "required",
                "ConvertToAac": "required",
            }}), encoding="utf-8")
        cls.fixture = cls.root / "fixture.flac"
        checked(ARGS.ffmpeg, "-v", "error", "-f", "lavfi", "-i",
                "sine=frequency=997:sample_rate=48000:duration=1.3", "-ac", "2",
                "-c:a", "flac", "-sample_fmt", "s32", "-bits_per_raw_sample", "24",
                "-metadata", "title=Title \u97f3\u697d", "-metadata", "album=Album",
                "-metadata", "comment=Comment", "-metadata", "track=2/12", cls.fixture)
        image_path = cls.root / "image.png"
        checked(ARGS.ffmpeg, "-v", "error", "-f", "lavfi", "-i",
                "color=red:size=16x16", "-frames:v", "1", "-threads", "1", image_path)
        cls.image = image_path.read_bytes()
        original = cls.fixture.read_bytes()
        metadata, audio_offset = blocks(original)
        for index, (kind, payload) in enumerate(metadata):
            if kind == 4:
                vendor_size = int.from_bytes(payload[:4], "little")
                count_offset = 4 + vendor_size
                count = int.from_bytes(payload[count_offset:count_offset + 4], "little")
                additions = [b"ARTIST=Artist One", b"ARTIST=Artist Two",
                             "X_CUSTOM=Custom \u00e9".encode("utf-8")]
                metadata[index] = (kind, payload[:count_offset] + struct.pack("<I", count + 3) +
                                   payload[count_offset + 4:] +
                                   b"".join(struct.pack("<I", len(tag)) + tag for tag in additions))
        samples = int.from_bytes(metadata[0][1][10:18], "big") & ((1 << 36) - 1)
        track = lambda offset, number, indices: (
            struct.pack(">QB", offset, number) + b"TESTISRC1234" + bytes(14) +
            bytes([len(indices)]) + b"".join(indices))
        cue = (bytes(128) + bytes(8) + bytes(1) + bytes(258) + bytes([2]) +
               track(0, 1, [bytes(8) + b"\x01" + bytes(3)]) + track(samples, 255, []))
        metadata += [(2, b"TEST\x00opaque application bytes\xff"),
                     (3, struct.pack(">QQH", 0, 0, 1024)), (5, cue),
                     (6, picture(cls.image, 3, "Front \u97f3")),
                     (6, picture(cls.image, 4, "Back")),
                     (10, b"opaque reserved block")]
        prefix = b"fLaC" + b"".join(
            bytes([kind | (128 if index == len(metadata) - 1 else 0)]) +
            len(payload).to_bytes(3, "big") + payload
            for index, (kind, payload) in enumerate(metadata))
        cls.fixture.write_bytes(prefix + original[audio_offset:])
        cls.prefix = prefix
        cls.plain = original
        # Repair tests need artwork descriptors that match the image, or flac.picture-descriptor would fire.
        accurate = [(kind, picture(cls.image, payload[3], "Front \u97f3" if payload[3] == 3 else "Back",
                                   descriptor=None) if kind == 6 else payload) for kind, payload in metadata]
        cls.repair_fixture = cls.root / "repair-fixture.flac"
        cls.repair_fixture.write_bytes(b"fLaC" + b"".join(
            bytes([kind | (128 if index == len(accurate) - 1 else 0)]) + len(payload).to_bytes(3, "big") + payload
            for index, (kind, payload) in enumerate(accurate)) + original[audio_offset:])

    @classmethod
    def tearDownClass(cls):
        cls.environment.stop()
        if os.name == "nt":
            shutil.rmtree("\\\\?\\" + str(cls.root))
        cls.temporary.cleanup()

    def setUp(self):
        self.work = Path(tempfile.mkdtemp(dir=self.root))
        self.source = self.work / "input \u97f3"
        self.source.mkdir()
        self.output = self.work / "output \u00e9"
        self.catalog_database = self.work / "catalog-db" / "catalog.sqlite"
        settings = json.loads(type(self).config.read_text(encoding="utf-8"))
        settings["Catalog"] = {**settings.get("Catalog", {}),
                               "DatabasePath": str(self.catalog_database)}
        self.config = self.work / "config.json"
        self.config.write_text(json.dumps(settings), encoding="utf-8")
        self.name = "track's (one) \u97f3.flac"
        self.track = self.source / self.name
        self.track.write_bytes(self.fixture.read_bytes())
        self.original_hash = hashlib.sha256(self.track.read_bytes()).digest()

    def config_environment(self, environment=None):
        env = os.environ.copy() if environment is None else environment.copy()
        config_root = Path(tempfile.mkdtemp(prefix="config-home-", dir=self.work))
        if os.name == "nt":
            env["LOCALAPPDATA"] = str(config_root / "local-app-data")
        elif sys.platform == "darwin":
            env["HOME"] = str(config_root / "home")
        else:
            env["XDG_CONFIG_HOME"] = str(config_root / "xdg-config")
        return env

    def test_worker_structured_progress_for_all_operations(self):
        source = self.work / "progress-library"
        source.mkdir()
        for index in range(3):
            album = source / f"album-{index}"
            album.mkdir()
            (album / "track 音.flac").write_bytes(self.plain)
        repair_source = self.work / "repair-library"
        repair_source.mkdir()
        repair_data = add_vorbis_comments(self.repair_fixture.read_bytes(),
                                         ["CDTOC=A+96+1234", "CDTOC=A+96+1234"])
        for index in range(3):
            (repair_source / f"repair-{index}.flac").write_bytes(repair_data)
        def snapshot(root):
            return {p.relative_to(root): (p.is_dir(), p.stat().st_mtime_ns,
                                         None if p.is_dir() else p.read_bytes())
                    for p in root.rglob("*")}
        before, repair_before = snapshot(source), snapshot(repair_source)
        output = self.work / "progress-output"
        config = self.work / "progress-config.json"
        settings = json.loads(self.config.read_text(encoding="utf-8"))
        settings.update(OutDirectory=str(output), AlbumsSplitThreshold=1, Incremental=True,
                        MetadataScanMaxThreads=2, DecodeWorkers=2,
                        MediaDirectoryList=[{
                            "LibraryId": "c0a80123-4567-489a-bcde-123456789abc",
                            "isActive": True, "mediaPath": str(source)}])
        config.write_text(json.dumps(settings), encoding="utf-8")
        events = queue.Queue()
        with (self.work / "worker-progress.stderr").open("w+", encoding="utf-8") as errors:
            process = subprocess.Popen([str(ARGS.converter), "--worker"], stdin=subprocess.PIPE,
                                       stdout=subprocess.PIPE, stderr=errors, text=True, encoding="utf-8",
                                       env=self.config_environment())
            def read_events():
                for line in process.stdout:
                    events.put(json.loads(line))
                events.put(None)
            reader = threading.Thread(target=read_events, daemon=True)
            reader.start()
            try:
                ready = events.get(timeout=30)
                self.assertIn("progress.structured.v1", ready["features"])
                request_number = 0
                def request(operation, parameters, mode="run", success=True):
                    nonlocal request_number
                    request_number += 1
                    request_id = f"progress-{request_number}"
                    process.stdin.write(json.dumps({
                        "protocolVersion": 1, "requestId": request_id, "type": mode,
                        "operation": operation, "parameters": {"configPath": str(config), **parameters},
                    }, ensure_ascii=False) + "\n")
                    process.stdin.flush()
                    snapshots = []
                    while True:
                        event = events.get(timeout=30)
                        self.assertIsNotNone(event, "Worker ended before completing its request")
                        self.assertEqual(event["requestId"], request_id)
                        if event["type"] == "progress":
                            data = event["progress"]
                            self.assertGreater(data["sequence"], snapshots[-1]["sequence"] if snapshots else 0)
                            self.assertGreaterEqual(data["overallFraction"],
                                                    snapshots[-1]["overallFraction"] if snapshots else 0)
                            self.assertGreaterEqual(data["overallFraction"], 0)
                            self.assertLess(data["overallFraction"], 1)
                            self.assertGreaterEqual(data["completed"], 0)
                            if data["total"] is not None:
                                self.assertLessEqual(data["completed"], data["total"])
                            snapshots.append(data)
                        if event["type"] == "completed":
                            if event["status"] != ("succeeded" if success else "failed"):
                                errors.flush()
                                errors.seek(0)
                                self.fail(f"{operation}: {event}\n{errors.read()}")
                            break
                    self.assertTrue(snapshots, operation)
                    self.assertEqual(snapshots[0]["sequence"], 1, "New request retained old progress")
                    return snapshots

                for target in ("flac", "mp3"):
                    parameters = {"inputPath": str(source), "target": target}
                    preview = request("convert", parameters, "preview")
                    discovery = [p for p in preview if p["phase"] == "conversion.discovery"]
                    self.assertTrue(discovery)
                    self.assertTrue(all(p["total"] is None for p in discovery))
                    estimates = [p["estimatedFraction"] for p in discovery if "estimatedFraction" in p]
                    self.assertTrue(estimates, "Conversion discovery did not report its layout estimate")
                    self.assertEqual(estimates[-1], 1.0)
                    self.assertFalse((output / ("normalized-flac" if target == "flac" else "converted-mp3")).exists())
                    self.assertTrue(any(p["phase"] == "conversion.planning" for p in preview))
                    converted = request("convert", parameters)
                    installed = [p for p in converted if p["phase"] == "conversion.execution"]
                    self.assertEqual(installed[-1]["completed"], 3)
                    self.assertTrue(any(p["phase"] == "conversion.finalization" for p in converted))
                for asynchronous, profile in (
                    (False, "standard"),
                    (True, "standard"),
                    (False, "analyze"),
                    (True, "analyze"),
                ):
                    settings["UseAsyncMetadataReads"] = asynchronous
                    config.write_text(json.dumps(settings), encoding="utf-8")
                    scanned = request("catalog", {"inputPath": str(source), "profile": profile, "fullRescan": True,
                                                   "archiveFlacMetadata": True, "exportJson": True})
                    metadata = [p for p in scanned if p["phase"] == "scan.metadata"]
                    self.assertEqual(metadata[-1]["completed"], 3)
                    self.assertEqual(metadata[-1]["total"], 3)
                    self.assertEqual(metadata[-1]["state"], "finished")
                    self.assertTrue(all(not Path(p["item"]["path"]).is_absolute()
                                        for p in metadata if "item" in p))
                    self.assertTrue(any(p["phase"] == "scan.publication" for p in scanned))
                cached = request("catalog", {"inputPath": str(source), "profile": "analyze"})
                self.assertEqual([p for p in cached if p["phase"] == "scan.metadata"][-1]["completed"], 3)
                advanced = request("catalog", {
                    "inputPath": str(source), "profile": "standard", "fullRescan": True,
                    "groupOverrides": {"rawTags": False, "findings": False},
                })
                self.assertTrue(any(p["phase"] == "scan.publication" for p in advanced))
                database = Path(settings["Catalog"]["DatabasePath"])
                self.assertTrue(database.is_file())
                with closing(sqlite3.connect(database)) as connection:
                    self.assertEqual(connection.execute("PRAGMA user_version").fetchone()[0], 3)
                    self.assertEqual(connection.execute("SELECT COUNT(*) FROM files").fetchone()[0], 3)
                    record = json.loads(connection.execute(
                        "SELECT record_json FROM files LIMIT 1").fetchone()[0])
                    self.assertNotIn("G4", record["extractionGroups"])
                    self.assertNotIn("G6", record["extractionGroups"])
                    self.assertEqual(record["support"]["nativeInventory"], "not_requested")
                    self.assertFalse(record["rawTags"])
                report = self.work / "progress-duplicates.json"
                library_id = settings["MediaDirectoryList"][0]["LibraryId"]
                duplicated = request("duplicates", {"libraryIds": [library_id], "reportPath": str(report)})
                phases = {p["phase"] for p in duplicated}
                self.assertTrue({"duplicates.indexing", "duplicates.candidates", "duplicates.matching",
                                 "duplicates.comparison", "duplicates.report"} <= phases)
                albums = json.loads(report.read_text(encoding="utf-8"))["groups"][0]["albums"]
                copied = request("duplicates", {"libraryIds": [library_id],
                                               "duplicateQuarantinePaths": albums[:2]})
                self.assertEqual(len([p for p in copied if p["phase"] == "quarantine.copy"
                                      and p["state"] == "finished"]), 2)
                self.assertEqual(len(list((output / "quarantine").rglob("move.json"))), 2)
                repaired_parameters = {"inputPath": str(repair_source), "rules": ["flac.duplicate-comments"],
                                       "jobs": 2}
                request("repair", repaired_parameters, "preview")
                self.assertFalse((output / "repaired-metadata").exists())
                repaired = request("repair", repaired_parameters)
                self.assertEqual([p for p in repaired if p["phase"] == "repair.installation"][-1]["completed"], 3)
                request("convert", {"inputPath": str(source), "target": "flac"}, success=False)
                self.assertEqual(snapshot(source), before)
                self.assertEqual(snapshot(repair_source), repair_before)
            finally:
                process.stdin.close()
                try:
                    process.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait(timeout=10)
                reader.join(timeout=5)
                process.stdout.close()

    def write_menu_config(self, settings, environment=None):
        configured = settings.get("Library", {}).get("MediaDirectoryList", [])
        configured += settings.get("MediaDirectoryList", [])
        duplicate_roots = {}
        for library in configured:
            if "LibraryId" not in library and isinstance(library.get("mediaPath"), str):
                stable_root = Path(library["mediaPath"]).resolve()
                identity = stable_root.as_uri()
                occurrence = duplicate_roots.get(identity, 0)
                duplicate_roots[identity] = occurrence + 1
                if occurrence:
                    identity += f"#configured-entry-{occurrence + 1}"
                library["LibraryId"] = str(uuid.uuid5(uuid.NAMESPACE_URL, identity))
        env = self.config_environment(environment)
        if os.name == "nt":
            config_dir = Path(env["LOCALAPPDATA"]) / "AudioLibraryToolkit" / "v1"
        elif sys.platform == "darwin":
            config_dir = Path(env["HOME"]) / "Library" / "Application Support" / "AudioLibraryToolkit" / "v1"
        else:
            config_dir = Path(env["XDG_CONFIG_HOME"]) / "AudioLibraryToolkit" / "v1"
        config_dir.mkdir(parents=True)
        self.menu_config_path = config_dir / "config.json"
        self.menu_config_path.write_text(json.dumps(settings), encoding="utf-8")
        return env

    def convert(self, *extra, success=True, target="mp3", config=None):
        env = os.environ.copy()
        env["LOCALAPPDATA"] = str(self.work / "local-app-data")
        result = run(ARGS.converter, "convert", self.source, "--output-dir", self.output,
                     "--config", config or self.config, *(("--to", target) if target else ()), *extra, env=env)
        self.assertEqual(result.returncode == 0, success, result.stdout + result.stderr)
        self.assertEqual(hashlib.sha256(self.track.read_bytes()).digest(), self.original_hash)
        self.assertNotIn("Completion summary:", result.stdout)
        self.assertNotIn("Processing:", result.stdout + result.stderr)
        self.assertNotIn("frame=", result.stdout + result.stderr)
        if success:
            self.assertIn("Conversion started:", result.stdout)
            self.assertRegex(result.stdout,
                             r"Conversion discovery: \d+ entries \(total unknown\), \d+ audio files, .* \[done\]")
            self.assertRegex(result.stdout,
                             r"Conversion planning: (\d+)/\1 destinations \(100%\), .* \[done\]")
            self.assertLess(result.stdout.index("Conversion planning:"), result.stdout.index("Conversion started:"))
            self.assertIn("Conversion completed:", result.stdout)
            self.assertNotIn("Encoder/vendor text differs; this is an informational generated-field change.",
                             result.stdout)
            self.assertNotIn("Generated encoder/vendor or MP4 container/stream metadata differs; informational only.",
                             result.stdout)
            log_line = next(line for line in result.stdout.splitlines()
                            if "Session log: " in line)
            log_path = Path(log_line.split("Session log: ", 1)[1])
            self.assertTrue(log_path.is_file())
            self.assertIn("Request finished: completed", log_path.read_text(encoding="utf-8"))
        return result

    def repair(self, source=None, *extra, output=None, config=None):
        env = os.environ.copy()
        env["LOCALAPPDATA"] = str(self.work / "local-app-data")
        result = run(ARGS.converter, "repair", source or self.source,
                     "--output-dir", output or self.output,
                     "--config", config or self.config, *extra, env=env)
        return result

    def assert_summary(self, result, status, completed, unit, copied=0, failed=0, started=True):
        self.assertIn(f"Completion summary: {status}", result.stdout)
        self.assertIn(f"Completed: {completed} {unit}; copied: {copied} files unchanged; "
                      f"failed: {failed} {'work items' if started else 'preflight checks'}", result.stdout)
        self.assertRegex(result.stdout, r"Elapsed: \d+ ms")
        self.assertEqual(result.stdout.count("Completion summary:"), 1)

    def session_log(self, result):
        path = Path(next(line.split("Session log: ", 1)[1]
                         for line in result.stdout.splitlines() if "Session log: " in line))
        return path.read_text(encoding="utf-8")

    def probe(self, path):
        return json.loads(checked(ARGS.ffprobe, "-v", "error", "-show_format", "-show_streams",
                                  "-of", "json", path).stdout)

    def make_aac_m4a(self, path, sample_rate):
        checked(ARGS.ffmpeg, "-v", "error", "-f", "lavfi", "-i",
                f"sine=frequency=997:sample_rate={sample_rate}:duration=1.3", "-ac", "2",
                "-c:a", "aac", "-b:a", "128k", path)

    def mp3(self):
        return self.destination() / Path(self.name).with_suffix(".mp3")

    def destination(self, target="mp3"):
        return self.output / {"flac": "normalized-flac", "mp3": "converted-mp3", "opus": "converted-opus",
                              "aac": "converted-aac"}[target] / self.source.name

    def audit(self, directory):
        report = json.loads((directory / "conversion-audit.json").read_text(encoding="utf-8"))
        self.assertEqual(report["schemaVersion"], 2)
        self.assertEqual(Path(report["output"]), directory)
        return report

    def job_environment(self, **hooks):
        env = os.environ.copy()
        env["LOCALAPPDATA"] = str(self.work / "local-app-data")
        env["AUDIOLIBRARYTOOLKIT_STATE_DIR"] = str(self.work / "job-state")
        for key in ("AUDIOLIBRARYTOOLKIT_TEST_PAUSE_AFTER_ITEMS", "AUDIOLIBRARYTOOLKIT_TEST_EXIT_AFTER_ITEMS",
                    "AUDIOLIBRARYTOOLKIT_TEST_PAUSE_ON_BEGIN",
                    "AUDIOLIBRARYTOOLKIT_TEST_PAUSE_AFTER_DISCOVERY"):
            env.pop(key, None)
        env.update({f"AUDIOLIBRARYTOOLKIT_TEST_{name}": str(value) for name, value in hooks.items()})
        return env

    def job_records(self, env, *extra):
        result = run(ARGS.converter, "jobs", "list", "--json", *extra, env=env)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return [json.loads(line) for line in result.stdout.splitlines() if line.startswith("{")]

    def job_library(self, albums=3, tracks=2):
        library = self.work / "job library \u97f3"
        for album in range(albums):
            folder = library / f"album {album}"
            folder.mkdir(parents=True)
            for track in range(tracks):
                (folder / f"{track + 1:02d} track.flac").write_bytes(self.plain)
            (folder / "notes.txt").write_text(f"album {album}", encoding="utf-8")
        return library, {p: p.read_bytes() for p in library.rglob("*") if p.is_file()}

    def job_convert(self, library, env, *extra, config=None):
        return run(ARGS.converter, "convert", library, "--output-dir", self.output, "--config",
                   config or self.config, "--to", "mp3", "--jobs", "1", *extra, env=env)

    def assert_converted_library(self, library, sources):
        self.assertEqual({p: p.read_bytes() for p in library.rglob("*") if p.is_file()}, sources)
        destination = self.output / "converted-mp3" / library.name
        mp3s = sorted(destination.rglob("*.mp3"))
        self.assertEqual(len(mp3s), sum(1 for p in sources if p.suffix == ".flac"))
        for mp3 in mp3s:
            self.assertEqual(self.probe(mp3)["streams"][0]["codec_name"], "mp3")
        self.assertEqual(len(list(destination.rglob("notes.txt"))), len(list(library.glob("*"))))
        self.assertEqual(list(destination.rglob(".conversion-in-progress")), [])
        self.assertEqual(list(destination.rglob("*.tmp")), [])
        return destination

    def test_job_menu_banner_and_resume_after_abnormal_termination(self):
        library, sources = self.job_library(albums=2, tracks=1)
        libraries = [{"isActive": True, "mediaPath": str(library), "mediaName": "Renamed"}]
        stopped = self.legacy(libraries, env=self.job_environment(EXIT_AFTER_ITEMS=1))
        self.assertEqual(stopped.returncode, 70, stopped.stdout + stopped.stderr)
        env = self.job_environment()
        records = self.job_records(env)
        self.assertEqual([r["status"] for r in records], ["interrupted"])
        result = self.legacy(libraries, "5\n1\n1\nRESUME\n0\n", env=env)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("Unfinished work found (1)", result.stdout)
        self.assertIn("stopped abnormally", result.stdout)
        self.assertIn("Resuming job " + records[0]["jobId"], result.stdout)
        destination = self.output / "converted-mp3" / "Renamed"
        self.assertEqual(len(list(destination.rglob("*.mp3"))), 2)
        self.assertEqual(list(destination.rglob(".conversion-in-progress")), [])
        self.assertEqual({p: p.read_bytes() for p in library.rglob("*") if p.is_file()}, sources)
        self.assertEqual(self.job_records(env), [])

    def test_job_resume_after_abnormal_termination_skips_verified_outputs(self):
        library, sources = self.job_library()
        crashed = self.job_convert(library, self.job_environment(EXIT_AFTER_ITEMS=3))
        self.assertEqual(crashed.returncode, 70, crashed.stdout + crashed.stderr)
        env = self.job_environment()
        records = self.job_records(env)
        self.assertEqual(len(records), 1, records)
        record = records[0]
        self.assertEqual((record["operation"], record["status"]), ("convert", "interrupted"))
        self.assertIn(f"resume {record['jobId']}", crashed.stdout)
        destination = self.output / "converted-mp3" / library.name
        finished = {p: p.stat().st_mtime_ns for p in destination.rglob("*.mp3")}
        self.assertGreaterEqual(len(finished), 3)
        # A fresh run over the interrupted output is refused and points at the resumable job.
        fresh = self.job_convert(library, env)
        self.assertNotEqual(fresh.returncode, 0)
        self.assertIn(record["jobId"], fresh.stdout + fresh.stderr)
        resumed = run(ARGS.converter, "resume", record["jobId"], env=env)
        self.assertEqual(resumed.returncode, 0, resumed.stdout + resumed.stderr)
        self.assertIn("Resuming job", resumed.stdout)
        self.assert_converted_library(library, sources)
        for path, mtime in finished.items():
            self.assertEqual(path.stat().st_mtime_ns, mtime, f"{path} was converted again")
        self.assertEqual(self.job_records(env, "--all"), [])

    def test_job_manual_pause_exit_code_and_resume(self):
        library, sources = self.job_library()
        paused = self.job_convert(library, self.job_environment(PAUSE_AFTER_ITEMS=2))
        self.assertEqual(paused.returncode, 3, paused.stdout + paused.stderr)
        env = self.job_environment()
        [record] = self.job_records(env)
        self.assertEqual(record["status"], "paused")
        self.assertIn(f"Resume with: AudioLibraryToolkit resume {record['jobId']}", paused.stdout)
        self.assertLess(record["completed"], record["total"])
        listed = run(ARGS.converter, "jobs", "list", env=env)
        self.assertIn(record["jobId"], listed.stdout)
        self.assertIn("Next: continue: AudioLibraryToolkit resume", listed.stdout)
        resumed = run(ARGS.converter, "resume", record["jobId"], env=env)
        self.assertEqual(resumed.returncode, 0, resumed.stdout + resumed.stderr)
        self.assert_converted_library(library, sources)
        self.assertEqual(self.job_records(env, "--all"), [])

    def test_job_resume_rebuilds_corrupt_required_sidecar(self):
        library, sources = self.job_library(albums=2, tracks=1)
        paused = self.job_convert(library, self.job_environment(PAUSE_AFTER_ITEMS=1))
        self.assertEqual(paused.returncode, 3, paused.stdout + paused.stderr)
        env = self.job_environment()
        [record] = self.job_records(env)
        destination = self.output / "converted-mp3" / library.name
        sidecars = list(destination.rglob("*.flac-metadata"))
        self.assertTrue(sidecars, "the paused item should have a required metadata sidecar")
        sidecar = sidecars[0]
        sidecar.write_bytes(b"corrupt required metadata")

        resumed = run(ARGS.converter, "resume", record["jobId"], env=env)
        self.assertEqual(resumed.returncode, 0, resumed.stdout + resumed.stderr)
        self.assertNotEqual(sidecar.read_bytes(), b"corrupt required metadata")
        self.assert_converted_library(library, sources)

    def test_job_update_resume_rebuilds_missing_required_sidecar(self):
        library, sources = self.job_library(albums=2, tracks=1)
        paused = self.job_convert(library, self.job_environment(PAUSE_AFTER_ITEMS=1), "--update")
        self.assertEqual(paused.returncode, 3, paused.stdout + paused.stderr)
        env = self.job_environment()
        [record] = self.job_records(env)
        destination = self.output / "converted-mp3" / library.name
        sidecars = list(destination.rglob("*.flac-metadata"))
        self.assertTrue(sidecars, "the paused item should have a required metadata sidecar")
        sidecar = sidecars[0]
        sidecar.unlink()

        resumed = run(ARGS.converter, "resume", record["jobId"], env=env)
        self.assertEqual(resumed.returncode, 0, resumed.stdout + resumed.stderr)
        self.assertNotIn("not a trusted update manifest", resumed.stdout + resumed.stderr)
        self.assertTrue(sidecar.is_file(), "resume should rebuild audio when its required sidecar is missing")
        self.assert_converted_library(library, sources)

    def test_job_convert_error_limit_pauses_and_resume_continues(self):
        library, sources = self.job_library(albums=2, tracks=2)
        broken = sorted(library.rglob("*.flac"))[:2]
        for source in broken:
            source.write_bytes(b"invalid FLAC source")
        env = self.job_environment()
        limited = self.job_convert(library, env, "--continue-on-error", "--max-errors", "2")
        self.assertEqual(limited.returncode, 3, limited.stdout + limited.stderr)
        self.assertIn("error limit", limited.stdout)
        [record] = self.job_records(env)
        self.assertEqual((record["status"], record["pauseReason"]), ("paused", "error-limit"), record)
        for source in broken:
            source.write_bytes(sources[source])
        resumed = run(ARGS.converter, "resume", record["jobId"], env=env)
        self.assertEqual(resumed.returncode, 0, resumed.stdout + resumed.stderr)
        self.assert_converted_library(library, sources)
        self.assertEqual(self.job_records(env, "--all"), [])

    def test_job_worker_resume_overrides_error_policy_for_the_session(self):
        library, sources = self.job_library(albums=2, tracks=2)
        broken = sorted(library.rglob("*.flac"))[:2]
        for source in broken:
            source.write_bytes(b"invalid FLAC source")
        env = self.job_environment()
        limited = self.job_convert(library, env, "--continue-on-error", "--max-errors", "1")
        self.assertEqual(limited.returncode, 3, limited.stdout + limited.stderr)
        [record] = self.job_records(env)
        self.assertEqual((record["status"], record["pauseReason"]), ("paused", "error-limit"), record)

        def resume(request_id, parameters):
            payload = {"protocolVersion": 1, "requestId": request_id, "type": "run", "operation": "resume",
                       "parameters": {"jobId": record["jobId"], **parameters}}
            result = subprocess.run([str(ARGS.converter), "--worker"], input=json.dumps(payload) + "\n",
                                    capture_output=True, text=True, encoding="utf-8", env=env, timeout=300)
            events = [json.loads(line) for line in result.stdout.splitlines() if line.startswith("{")]
            return events, result

        events, result = resume("bad", {"maxErrors": 5})
        ready = next(event for event in events if event["type"] == "ready")
        self.assertIn("jobs.resume-error-policy.v1", ready["features"])
        self.assertTrue(any(event["type"] == "error" and "continueOnError" in event.get("message", "")
                            for event in events), result.stdout + result.stderr)

        events, result = resume("continue", {"continueOnError": True})
        completed = next(event for event in events if event["type"] == "completed")
        self.assertEqual(completed["status"], "failed", result.stdout + result.stderr)
        [after] = self.job_records(env)
        self.assertEqual(after["status"], "failed-items", after)
        self.assertEqual(len(after["failedItems"]), 2, after)
        self.assertEqual(after["invocation"]["parameters"].get("maxErrors"), 1, after)
        converted = list((self.output / "converted-mp3" / library.name).rglob("*.mp3"))
        self.assertEqual(len(converted), 2)
        self.assertEqual({p: p.read_bytes() for p in library.rglob("*") if p.is_file() and p not in broken},
                         {p: data for p, data in sources.items() if p not in broken})

    def test_job_retry_replaces_failed_destination_instead_of_skipping_it(self):
        library, sources = self.job_library(albums=1, tracks=1)
        source = next(library.rglob("*.flac"))
        source.write_bytes(b"invalid FLAC source")
        failed = self.job_convert(library, self.job_environment(), "--continue-on-error")
        self.assertNotEqual(failed.returncode, 0, failed.stdout + failed.stderr)
        env = self.job_environment()
        [record] = self.job_records(env)
        self.assertEqual(record["status"], "failed-items")
        self.assertEqual(len(record["failedItems"]), 1, record)

        source.write_bytes(sources[source])
        target = self.output / "converted-mp3" / library.name / Path(record["failedItems"][0])
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(b"failed destination")
        newer = source.stat().st_mtime + 60
        os.utime(target, (newer, newer))

        retried = run(ARGS.converter, "jobs", "retry", record["jobId"], env=env)
        self.assertEqual(retried.returncode, 0, retried.stdout + retried.stderr)
        self.assertEqual(self.probe(target)["streams"][0]["codec_name"], "mp3")
        self.assertEqual(self.job_records(env, "--all"), [], retried.stdout + retried.stderr)

    def test_job_resume_refuses_changed_output_settings_unless_accepted(self):
        library, sources = self.job_library(albums=2)
        config = self.work / "job-config.json"
        settings = json.loads(self.config.read_text(encoding="utf-8"))
        config.write_text(json.dumps(settings), encoding="utf-8")
        paused = self.job_convert(library, self.job_environment(PAUSE_AFTER_ITEMS=1), config=config)
        self.assertEqual(paused.returncode, 3, paused.stdout + paused.stderr)
        env = self.job_environment()
        [record] = self.job_records(env)
        settings["MetadataSidecars"]["Format"] = "json"
        config.write_text(json.dumps(settings), encoding="utf-8")
        refused = run(ARGS.converter, "resume", record["jobId"], env=env)
        self.assertNotEqual(refused.returncode, 0)
        self.assertIn("--accept-changes", refused.stdout + refused.stderr)
        self.assertEqual(self.job_records(env)[0]["status"], "paused")
        settings["MetadataSidecars"]["Format"] = "binary"
        config.write_text(json.dumps(settings), encoding="utf-8")
        resumed = run(ARGS.converter, "resume", record["jobId"], env=env)
        self.assertEqual(resumed.returncode, 0, resumed.stdout + resumed.stderr)
        self.assert_converted_library(library, sources)

    def test_job_update_resume_rebuilds_journaled_audio_after_accepted_profile_change(self):
        library, sources = self.job_library(albums=2, tracks=1)
        config = self.work / "job-profile-config.json"
        settings = json.loads(self.config.read_text(encoding="utf-8"))
        config.write_text(json.dumps(settings), encoding="utf-8")
        paused = self.job_convert(library, self.job_environment(PAUSE_AFTER_ITEMS=1),
                                  "--update", config=config)
        self.assertEqual(paused.returncode, 3, paused.stdout + paused.stderr)
        env = self.job_environment()
        [record] = self.job_records(env)
        destination = self.output / "converted-mp3" / library.name
        target = next(destination.rglob("*.mp3"))
        original_output = target.read_bytes()

        settings.setdefault("Tools", {}).setdefault("FFmpeg", {}).setdefault("Mp3", {})["VbrQuality"] = 9
        config.write_text(json.dumps(settings), encoding="utf-8")
        refused = run(ARGS.converter, "resume", record["jobId"], env=env)
        self.assertNotEqual(refused.returncode, 0)
        self.assertIn("--accept-changes", refused.stdout + refused.stderr)

        resumed = run(ARGS.converter, "resume", record["jobId"], "--accept-changes", env=env)
        self.assertEqual(resumed.returncode, 0, resumed.stdout + resumed.stderr)
        self.assertNotEqual(target.read_bytes(), original_output,
                            "accepted profile changes must re-encode journaled audio")
        self.assert_converted_library(library, sources)

    def test_job_resume_ignores_torn_journal_line(self):
        library, sources = self.job_library(albums=3)
        crashed = self.job_convert(library, self.job_environment(EXIT_AFTER_ITEMS=2))
        self.assertEqual(crashed.returncode, 70, crashed.stdout + crashed.stderr)
        env = self.job_environment()
        [record] = self.job_records(env)
        # The crash-safe journal and run identity live in the output marker; the per-user registry only
        # records the job.
        marker = self.output / "converted-mp3" / library.name / ".conversion-in-progress"
        journal = marker / "journal.jsonl"
        self.assertTrue(journal.is_file())
        self.assertEqual(json.loads((marker / "run.json").read_text(encoding="utf-8"))["jobId"], record["jobId"])
        registry = self.work / "job-state" / "jobs" / record["jobId"]
        self.assertEqual(sorted(p.name for p in registry.iterdir()), ["job.json"])
        with journal.open("ab") as stream:
            stream.write(b'0badc0de {"type":"item","key":"tor')
        # A second interruption must leave its session on a separate valid line.
        interrupted_again = run(ARGS.converter, "resume", record["jobId"],
                                env=self.job_environment(EXIT_AFTER_ITEMS=1))
        self.assertEqual(interrupted_again.returncode, 70, interrupted_again.stdout + interrupted_again.stderr)
        events = []
        for line in journal.read_text(encoding="utf-8").splitlines():
            try:
                events.append(json.loads(line.split(" ", 1)[1]))
            except json.JSONDecodeError:
                pass  # The intentionally torn line must not swallow a later session.
        self.assertEqual(sum(event["e"] == "session" for event in events), 2)
        resumed = run(ARGS.converter, "resume", record["jobId"], env=env)
        self.assertEqual(resumed.returncode, 0, resumed.stdout + resumed.stderr)
        self.assert_converted_library(library, sources)

    def test_job_registry_write_failure_refuses_to_start_media_work(self):
        library, sources = self.job_library(albums=1)
        env = self.job_environment()
        Path(env["AUDIOLIBRARYTOOLKIT_STATE_DIR"]).write_text("not a directory", encoding="utf-8")
        refused = self.job_convert(library, env)
        self.assertNotEqual(refused.returncode, 0)
        self.assertIn("cannot persist job", refused.stdout + refused.stderr)
        self.assertEqual(list(self.output.rglob("*.mp3")), [])
        self.assertEqual({p: p.read_bytes() for p in library.rglob("*") if p.is_file()}, sources)

    def test_job_resume_refuses_marker_owned_by_another_job(self):
        library, _ = self.job_library(albums=2)
        paused = self.job_convert(library, self.job_environment(PAUSE_AFTER_ITEMS=1))
        self.assertEqual(paused.returncode, 3, paused.stdout + paused.stderr)
        env = self.job_environment()
        [record] = self.job_records(env)
        identity = self.output / "converted-mp3" / library.name / ".conversion-in-progress" / "run.json"
        original = identity.read_text(encoding="utf-8")
        identity.write_text(original.replace(record["jobId"], "job-owned-elsewhere"), encoding="utf-8")
        refused = run(ARGS.converter, "resume", record["jobId"], env=env)
        self.assertNotEqual(refused.returncode, 0)
        self.assertIn("job-owned-elsewhere", refused.stdout + refused.stderr)
        self.assertEqual(identity.read_text(encoding="utf-8"),
                         original.replace(record["jobId"], "job-owned-elsewhere"))

    def test_job_dismiss_keeps_partial_output_and_marker(self):
        library, _ = self.job_library(albums=2)
        paused = self.job_convert(library, self.job_environment(PAUSE_AFTER_ITEMS=1))
        self.assertEqual(paused.returncode, 3, paused.stdout + paused.stderr)
        env = self.job_environment()
        [record] = self.job_records(env)
        destination = self.output / "converted-mp3" / library.name
        offline = destination.with_name(destination.name + "-offline")
        destination.rename(offline)
        self.assertEqual(self.job_records(env), [])
        [stale] = self.job_records(env, "--all")
        self.assertEqual((stale["jobId"], stale["status"]), (record["jobId"], "stale"))
        offline.rename(destination)
        self.assertEqual(self.job_records(env)[0]["status"], "paused")
        before = sorted(p.relative_to(destination) for p in destination.rglob("*"))
        dismissed = run(ARGS.converter, "jobs", "dismiss", record["jobId"], env=env)
        self.assertEqual(dismissed.returncode, 0, dismissed.stdout + dismissed.stderr)
        self.assertIn("in-progress marker", dismissed.stdout)
        self.assertEqual(sorted(p.relative_to(destination) for p in destination.rglob("*")), before)
        self.assertEqual(self.job_records(env, "--all"), [])
        missing = run(ARGS.converter, "resume", record["jobId"], env=env)
        self.assertNotEqual(missing.returncode, 0)

    def test_job_large_paused_journal_does_not_delay_listing_or_dismissal(self):
        library, sources = self.job_library(albums=2, tracks=1)
        paused = self.job_convert(library, self.job_environment(PAUSE_AFTER_ITEMS=1))
        self.assertEqual(paused.returncode, 3, paused.stdout + paused.stderr)
        env = self.job_environment()
        [record] = self.job_records(env)
        marker = Path(record["output"]) / ".conversion-in-progress"
        journal = marker / "journal.jsonl"
        original = journal.read_bytes()
        padding = json.dumps({"e": "scanned", "s": "fixture", "record": {"padding": "x" * 16384}}).encode()
        line = f"{zlib.crc32(padding):08x} ".encode() + padding + b"\n"
        with journal.open("wb") as stream:
            for _ in range(4096):
                stream.write(line)
            stream.write(original)
        before = hashlib.sha256(journal.read_bytes()).digest()
        listed = subprocess.run([str(ARGS.converter), "jobs", "list", "--json"], env=env,
                                capture_output=True, text=True, timeout=2)
        self.assertEqual(listed.returncode, 0, listed.stdout + listed.stderr)
        [listed_record] = [json.loads(line) for line in listed.stdout.splitlines() if line.startswith("{")]
        self.assertEqual((listed_record["jobId"], listed_record["status"]), (record["jobId"], "paused"))
        dismissed = subprocess.run([str(ARGS.converter), "jobs", "dismiss", record["jobId"]], env=env,
                                   capture_output=True, text=True, timeout=2)
        self.assertEqual(dismissed.returncode, 0, dismissed.stdout + dismissed.stderr)
        self.assertEqual(hashlib.sha256(journal.read_bytes()).digest(), before)
        self.assertEqual(self.job_records(env, "--all"), [])
        self.assertEqual({p: p.read_bytes() for p in library.rglob("*") if p.is_file()}, sources)

    def test_job_interrupted_listing_retains_repeated_stop_suspects(self):
        library, sources = self.job_library(albums=2, tracks=1)
        paused = self.job_convert(library, self.job_environment(PAUSE_AFTER_ITEMS=1))
        self.assertEqual(paused.returncode, 3, paused.stdout + paused.stderr)
        env = self.job_environment()
        [record] = self.job_records(env)
        record_path = Path(env["AUDIOLIBRARYTOOLKIT_STATE_DIR"]) / "jobs" / record["jobId"] / "job.json"
        saved = json.loads(record_path.read_text(encoding="utf-8"))
        saved.update(state="running", sessions=3)
        record_path.write_text(json.dumps(saved), encoding="utf-8")
        journal = Path(record["output"]) / ".conversion-in-progress" / "journal.jsonl"
        with journal.open("ab") as stream:
            for event in [{"e": "session"}, {"e": "start", "s": "repeated.flac"},
                          {"e": "session"}, {"e": "start", "s": "repeated.flac"}]:
                payload = json.dumps(event).encode()
                stream.write(f"{zlib.crc32(payload):08x} ".encode() + payload + b"\n")
        [interrupted] = self.job_records(env)
        self.assertEqual(interrupted["status"], "interrupted")
        self.assertEqual(interrupted["suspects"], ["repeated.flac"])
        self.assertEqual({p: p.read_bytes() for p in library.rglob("*") if p.is_file()}, sources)

    def test_job_repair_pause_and_resume(self):
        library = self.work / "repair job library"
        library.mkdir()
        data = add_vorbis_comments(self.repair_fixture.read_bytes(), ["CDTOC=A+96+1234", "CDTOC=A+96+1234"])
        for index in range(4):
            (library / f"repair-{index}.flac").write_bytes(data)
        sources = {p: p.read_bytes() for p in library.rglob("*")}
        repaired_root = self.work / "repair job output"
        common = ("--output-dir", repaired_root, "--config", self.config, "--rules", "flac.duplicate-comments",
                  "--jobs", "1")
        paused = run(ARGS.converter, "repair", library, *common, env=self.job_environment(PAUSE_AFTER_ITEMS=1))
        self.assertEqual(paused.returncode, 3, paused.stdout + paused.stderr)
        self.assertIn("Repair result: paused", paused.stdout)
        env = self.job_environment()
        [record] = self.job_records(env)
        self.assertEqual((record["operation"], record["status"]), ("repair", "paused"))
        resumed = run(ARGS.converter, "resume", record["jobId"], env=env)
        self.assertEqual(resumed.returncode, 0, resumed.stdout + resumed.stderr)
        self.assertEqual({p: p.read_bytes() for p in library.rglob("*")}, sources)
        repaired = sorted(repaired_root.rglob("repair-*.flac"))
        self.assertEqual(len(repaired), 4)
        for path in repaired:
            self.assertEqual(vorbis_comments(path)[0].count(("CDTOC", "A+96+1234")), 1)
        self.assertEqual(list(repaired_root.rglob(".repair-in-progress")), [])
        self.assertEqual(self.job_records(env, "--all"), [])

    def test_job_repair_can_pause_during_preparation_and_resume(self):
        library = self.work / "repair preparation library"
        library.mkdir()
        data = add_vorbis_comments(self.repair_fixture.read_bytes(), ["CDTOC=A+96+1234", "CDTOC=A+96+1234"])
        for index in range(3):
            (library / f"repair-{index}.flac").write_bytes(data)
        output = self.work / "repair preparation output"
        paused = run(ARGS.converter, "repair", library, "--output-dir", output, "--config", self.config,
                     "--rules", "flac.duplicate-comments", env=self.job_environment(PAUSE_ON_BEGIN=1))
        self.assertEqual(paused.returncode, 3, paused.stdout + paused.stderr)
        env = self.job_environment()
        [record] = self.job_records(env)
        self.assertEqual((record["operation"], record["status"]), ("repair", "paused"))
        marker = output / "repaired-metadata" / library.name / ".repair-in-progress"
        self.assertTrue(marker.is_dir())
        resumed = run(ARGS.converter, "resume", record["jobId"], env=env)
        self.assertEqual(resumed.returncode, 0, resumed.stdout + resumed.stderr)
        repaired = sorted((output / "repaired-metadata" / library.name).rglob("repair-*.flac"))
        self.assertEqual(len(repaired), 3)
        self.assertEqual(self.job_records(env, "--all"), [])

    def test_job_scan_pause_and_resume_publishes_complete_catalog(self):
        library, sources = self.job_library(albums=3, tracks=1)
        config = self.work / "scan-job-config.json"
        settings = json.loads(self.config.read_text(encoding="utf-8"))
        settings.update(AlbumsSplitThreshold=1, Incremental=True)
        config.write_text(json.dumps(settings), encoding="utf-8")
        catalog = self.catalog_artifacts_for_source(library)
        common = ("--output-dir", self.output, "--config", config)
        paused = run(ARGS.converter, "catalog", "--store", "json", library, *common, env=self.job_environment(PAUSE_AFTER_ITEMS=1))
        self.assertEqual(paused.returncode, 3, paused.stdout + paused.stderr)
        env = self.job_environment()
        [record] = self.job_records(env)
        self.assertEqual((record["operation"], record["status"]), ("catalog", "paused"))
        self.assertIn(f"resume {record['jobId']}", paused.stdout)
        self.assertFalse(self.catalog_database.exists())
        self.assertFalse(catalog.exists() and any(catalog.glob("media_out_*.json")))
        resumed = run(ARGS.converter, "resume", record["jobId"], env=env)
        self.assertEqual(resumed.returncode, 0, resumed.stdout + resumed.stderr)
        batches = sorted(catalog.glob("media_out_*.json"))
        self.assertEqual(len(batches), 3, batches)
        with closing(sqlite3.connect(self.catalog_database)) as connection:
            self.assertEqual(connection.execute("SELECT COUNT(*) FROM current_files").fetchone()[0], 3)
        self.assertEqual({p: p.read_bytes() for p in library.rglob("*") if p.is_file()}, sources)
        self.assertEqual(self.job_records(env, "--all"), [])

    def test_job_scan_pause_after_discovery_keeps_catalog_unpublished(self):
        library, sources = self.job_library(albums=3, tracks=2)
        config = self.work / "scan-cache-config.json"
        settings = json.loads(self.config.read_text(encoding="utf-8"))
        settings.update(Incremental=True)
        config.write_text(json.dumps(settings), encoding="utf-8")
        common = ("--output-dir", self.output, "--config", config)
        first = run(ARGS.converter, "catalog", "--store", "json", library, *common, env=self.job_environment())
        self.assertEqual(first.returncode, 0, first.stdout + first.stderr)
        # Every track is now cached; an album-boundary pause must not walk the rest of the batch.
        paused = run(ARGS.converter, "catalog", "--store", "json", library, *common,
                     env=self.job_environment(PAUSE_AFTER_DISCOVERY=1))
        self.assertEqual(paused.returncode, 3, paused.stdout + paused.stderr)
        env = self.job_environment()
        [record] = self.job_records(env)
        self.assertEqual((record["status"], record["completed"]), ("paused", 0), record)
        resumed = run(ARGS.converter, "resume", record["jobId"], env=env)
        self.assertEqual(resumed.returncode, 0, resumed.stdout + resumed.stderr)
        catalog = self.catalog_artifacts_for_source(library)
        albums = [album for part in catalog.glob("media_out_*.json")
                  for album in json.loads(part.read_text(encoding="utf-8"))]
        self.assertEqual(sum(len(album["Tracks"]) for album in albums), 6)
        self.assertEqual({p: p.read_bytes() for p in library.rglob("*") if p.is_file()}, sources)
        self.assertEqual(self.job_records(env, "--all"), [])

    def test_job_catalog_resume_publishes_sqlite_without_json(self):
        library, sources = self.job_library(albums=3, tracks=1)
        config = self.work / "sqlite-job-config.json"
        database = self.work / "sqlite-job" / "catalog.sqlite"
        settings = json.loads(self.config.read_text(encoding="utf-8"))
        library_id = str(uuid.uuid5(uuid.NAMESPACE_URL, library.as_uri()))
        configured = {"LibraryId": library_id, "mediaPath": str(library), "isActive": True}
        settings.update(AlbumsSplitThreshold=1, Incremental=True, Catalog={"DatabasePath": str(database)},
                        MediaDirectoryList=[configured])
        config.write_text(json.dumps(settings), encoding="utf-8")
        paused = run(ARGS.converter, "catalog", library, "--output-dir", self.output, "--config", config,
                     env=self.job_environment(PAUSE_AFTER_ITEMS=1))
        self.assertEqual(paused.returncode, 3, paused.stdout + paused.stderr)
        self.assertFalse(database.exists())
        env = self.job_environment()
        [record] = self.job_records(env)
        self.assertEqual((record["operation"], record["status"], record["completed"]), ("catalog", "paused", 1))
        competing = run(ARGS.converter, "catalog", library, "--output-dir", self.output, "--config", config,
                        env=env)
        self.assertNotEqual(competing.returncode, 0, competing.stdout + competing.stderr)
        self.assertIn(f"reserved by job {record['jobId']}", competing.stdout + competing.stderr)
        self.assertFalse(database.exists())
        alternate = self.work / "alternate-source"
        shutil.copytree(library, alternate)
        alternate_config = self.work / "alternate-catalog-config.json"
        alternate_config.write_text(json.dumps({
            **settings, "MediaDirectoryList": [{**configured, "mediaPath": str(alternate)}],
        }), encoding="utf-8")
        competing = run(ARGS.converter, "catalog", library_id, "--output-dir", self.output,
                        "--config", alternate_config, env=env)
        self.assertNotEqual(competing.returncode, 0, competing.stdout + competing.stderr)
        self.assertIn(f"reserved by job {record['jobId']}", competing.stdout + competing.stderr)
        self.assertFalse(database.exists())

        changed = {**settings, "RecursionDirectorySearchDepth": 1}
        config.write_text(json.dumps(changed), encoding="utf-8")
        refused = run(ARGS.converter, "resume", record["jobId"], "--accept-changes", env=env)
        self.assertNotEqual(refused.returncode, 0, refused.stdout + refused.stderr)
        self.assertIn("Restore them before resuming", refused.stdout + refused.stderr)
        self.assertIn("dismiss this job before starting a new catalog run", refused.stdout + refused.stderr)
        self.assertFalse(database.exists())

        changed_probe = {**settings, "Tools": {"FFmpeg": {"Probe": {"SizeBytes": 123456}}}}
        config.write_text(json.dumps(changed_probe), encoding="utf-8")
        refused = run(ARGS.converter, "resume", record["jobId"], "--accept-changes", env=env)
        self.assertNotEqual(refused.returncode, 0, refused.stdout + refused.stderr)
        self.assertIn("Restore them before resuming", refused.stdout + refused.stderr)
        self.assertFalse(database.exists())

        changed_mp3 = {**settings, "Tools": {"FFmpeg": {"Mp3": {"VbrQuality": 9}}}}
        config.write_text(json.dumps(changed_mp3), encoding="utf-8")
        job_dir = self.work / "job-state" / "jobs" / record["jobId"]
        saved_job = self.work / "saved-catalog-job"
        shutil.copytree(job_dir, saved_job)
        resumed = run(ARGS.converter, "resume", record["jobId"], env=env)
        self.assertEqual(resumed.returncode, 0, resumed.stdout + resumed.stderr)
        self.assertIn("reusing 1 checkpointed track record(s)", resumed.stdout)
        connection = sqlite3.connect(database)
        try:
            self.assertEqual(connection.execute("SELECT count(*) FROM current_files").fetchone(), (3,))
            self.assertEqual(connection.execute(
                "SELECT run_id, status FROM catalog_runs").fetchall(), [(record["jobId"], "committed")])
        finally:
            connection.close()
        self.assertFalse((self.output / "catalog-json").exists())
        self.assertEqual({p: p.read_bytes() for p in library.rglob("*") if p.is_file()}, sources)
        self.assertEqual(self.job_records(env, "--all"), [])

        # Recreate a surviving journal after SQLite committed but before job cleanup.
        shutil.copytree(saved_job, job_dir)
        replay = run(ARGS.converter, "resume", record["jobId"], env=env)
        self.assertEqual(replay.returncode, 0, replay.stdout + replay.stderr)
        self.assertIn(f"Catalog run '{record['jobId']}' was already committed", replay.stdout)
        with closing(sqlite3.connect(database)) as connection:
            self.assertEqual(connection.execute("SELECT generation FROM libraries").fetchone(), (1,))
            self.assertEqual(connection.execute("SELECT run_id FROM catalog_runs").fetchall(), [(record["jobId"],)])
        self.assertEqual(self.job_records(env, "--all"), [])

    def test_job_catalog_resume_refuses_publish_after_generation_changes(self):
        library, sources = self.job_library(albums=2, tracks=1)
        config = self.work / "sqlite-job-config.json"
        database = self.work / "sqlite-job" / "catalog.sqlite"
        settings = json.loads(self.config.read_text(encoding="utf-8"))
        settings.update(AlbumsSplitThreshold=1, Catalog={"DatabasePath": str(database)})
        config.write_text(json.dumps(settings), encoding="utf-8")
        command = (ARGS.converter, "catalog", library, "--output-dir", self.output, "--config", config)
        env = self.job_environment()
        initial = run(*command, env=env)
        self.assertEqual(initial.returncode, 0, initial.stdout + initial.stderr)
        paused = run(*command, env=self.job_environment(PAUSE_AFTER_ITEMS=1))
        self.assertEqual(paused.returncode, 3, paused.stdout + paused.stderr)
        [record] = self.job_records(env)
        connection = sqlite3.connect(database)
        try:
            # Model a management transaction that advances the generation while the job is paused.
            connection.execute("UPDATE libraries SET generation=generation+1, lifecycle_state='forgotten'")
            connection.commit()
            refused = run(ARGS.converter, "resume", record["jobId"], env=env)
            self.assertNotEqual(refused.returncode, 0, refused.stdout + refused.stderr)
            self.assertIn("catalog changed since this scan or preview began", refused.stdout + refused.stderr)
            self.assertEqual(connection.execute(
                "SELECT generation, lifecycle_state FROM libraries").fetchone(), (2, "forgotten"))
            self.assertEqual(connection.execute("SELECT count(*) FROM catalog_runs").fetchone(), (1,))
        finally:
            connection.close()
        self.assertEqual({p: p.read_bytes() for p in library.rglob("*") if p.is_file()}, sources)

    def test_job_scan_pause_during_discovery_is_resumable(self):
        library, sources = self.job_library(albums=3, tracks=1)
        for folder in range(2048):
            (library / f"empty folder {folder:04d}").mkdir()
        paused = run(ARGS.converter, "catalog", "--store", "json", library, "--output-dir", self.output, "--config", self.config,
                     env=self.job_environment(PAUSE_ON_BEGIN=1))
        self.assertEqual(paused.returncode, 3, paused.stdout + paused.stderr)
        self.assertNotIn("First pass: Completed", paused.stdout + paused.stderr)
        env = self.job_environment()
        [record] = self.job_records(env)
        self.assertEqual((record["operation"], record["status"], record["completed"]),
                         ("catalog", "paused", 0), record)
        catalog = self.catalog_artifacts_for_source(library)
        self.assertFalse(catalog.exists() and any(catalog.glob("media_out_*.json")))
        resumed = run(ARGS.converter, "resume", record["jobId"], env=env)
        self.assertEqual(resumed.returncode, 0, resumed.stdout + resumed.stderr)
        albums = [album for part in catalog.glob("media_out_*.json")
                  for album in json.loads(part.read_text(encoding="utf-8"))]
        self.assertEqual(sum(len(album["Tracks"]) for album in albums), 3)
        self.assertEqual({p: p.read_bytes() for p in library.rglob("*") if p.is_file()}, sources)
        self.assertEqual(self.job_records(env, "--all"), [])

    def test_job_menu_catalog_pause_resume_from_unfinished_work(self):
        library, sources = self.job_library(albums=3, tracks=1)
        libraries = [{"isActive": True, "mediaPath": str(library), "mediaName": "Scanned"}]
        paused = self.legacy(libraries, "2\n\nRUN\n", env=self.job_environment(PAUSE_AFTER_ITEMS=1),
                             AlbumsSplitThreshold=1)
        self.assertEqual(paused.returncode, 0, paused.stdout + paused.stderr)
        self.assertIn("Paused", paused.stdout)
        env = self.job_environment()
        [record] = self.job_records(env)
        self.assertEqual((record["operation"], record["status"]), ("catalog", "paused"))
        self.assertFalse(self.catalog_database.exists())
        result = self.legacy(libraries, "5\n1\n1\nRESUME\n0\n", env=env, AlbumsSplitThreshold=1)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("Unfinished work found (1)", result.stdout)
        with closing(sqlite3.connect(self.catalog_database)) as connection:
            self.assertEqual(connection.execute("SELECT count(*) FROM current_files").fetchone(), (3,))
        self.assertFalse((self.output / "catalog-json").exists())
        self.assertEqual({p: p.read_bytes() for p in library.rglob("*") if p.is_file()}, sources)
        self.assertEqual(self.job_records(env, "--all"), [])

        # Resuming through the menu must still offer the post-extraction removal confirmation.
        removed = next(iter(sources))
        removed.unlink()
        paused = self.legacy(libraries, "2\n\nRUN\n", env=self.job_environment(PAUSE_AFTER_ITEMS=1),
                             AlbumsSplitThreshold=1)
        self.assertEqual(paused.returncode, 0, paused.stdout + paused.stderr)
        self.assertIn("Paused", paused.stdout)
        result = self.legacy(libraries, "5\n1\n1\nRESUME\nREMOVE\n0\n", env=env, AlbumsSplitThreshold=1)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("Type REMOVE", result.stdout)
        with closing(sqlite3.connect(self.catalog_database)) as connection:
            self.assertEqual(connection.execute("SELECT count(*) FROM current_files").fetchone(), (2,))
        self.assertEqual({p: p.read_bytes() for p in library.rglob("*") if p.is_file()},
                         {p: data for p, data in sources.items() if p != removed})

    def test_job_worker_pause_control_list_and_resume(self):
        self.assert_job_worker_pause_and_resume("convert")

    def test_job_worker_scan_pause_inside_default_discovery_batch(self):
        self.assert_job_worker_pause_and_resume("catalog")

    def test_job_worker_repair_pause_control_and_resume(self):
        self.assert_job_worker_pause_and_resume("repair")

    def assert_job_worker_pause_and_resume(self, operation):
        library, sources = self.job_library(albums=4, tracks=3)
        if operation == "repair":
            data = add_vorbis_comments(self.repair_fixture.read_bytes(), ["CDTOC=A+96+1234", "CDTOC=A+96+1234"])
            for path in library.rglob("*.flac"):
                path.write_bytes(data)
            sources = {p: p.read_bytes() for p in library.rglob("*") if p.is_file()}
        env = self.job_environment()
        events = queue.Queue()
        process = subprocess.Popen([str(ARGS.converter), "--worker"], stdin=subprocess.PIPE,
                                   stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True,
                                   encoding="utf-8", env=env)
        def read_events():
            for line in process.stdout:
                events.put(json.loads(line))
            events.put(None)
        threading.Thread(target=read_events, daemon=True).start()
        def send(message):
            process.stdin.write(json.dumps({"protocolVersion": 1, **message}) + "\n")
            process.stdin.flush()
        def until(request_id, kind="completed", matches=lambda event: True):
            seen = []
            while True:
                event = events.get(timeout=120)
                self.assertIsNotNone(event, seen)
                seen.append(event)
                if event.get("requestId") == request_id and event["type"] == kind and matches(event):
                    return event, seen
        try:
            ready = events.get(timeout=30)
            self.assertIn("jobs.resume.v1", ready["features"])
            self.assertIn("operation.pause.v1", ready["features"])
            send({"requestId": "idle-pause", "type": "control", "action": "pause"})
            refused, _ = until("idle-pause", "error")
            self.assertIn("No running request", refused["message"])
            parameters = {"inputPath": str(library), "outputDirectory": str(self.output),
                          "configPath": str(self.config)}
            parameters.update({"target": "mp3", "jobs": 1} if operation == "convert" else
                              {"profile": "analyze", "exportJson": True} if operation == "catalog" else
                              {"rules": ["flac.duplicate-comments"], "jobs": 1})
            send({"requestId": operation, "type": "run", "operation": operation, "parameters": parameters})
            job, _ = until(operation, "job")
            self.assertEqual((job["operation"], job["resumed"]), (operation, False))
            if operation == "catalog":
                # The default 1000-album batch used to hide a pause until the whole scan was finished.
                until(operation, "progress", lambda event:
                      event.get("progress", {}).get("phase") == "scan.metadata" and
                      event["progress"]["completed"] > 0)
            send({"requestId": operation, "type": "control", "action": "pause", "scope": "item"})
            completed, seen = until(operation)
            self.assertIn("pauseRequested", [e["type"] for e in seen if e.get("requestId") == operation])
            self.assertEqual((completed["status"], completed["exitCode"], completed["jobId"]),
                             ("paused", 3, job["jobId"]))
            self.assertNotIn("diagnostics", completed)
            send({"requestId": "list", "type": "run", "operation": "listUnfinishedWork", "parameters": {}})
            listed, seen = until("list")
            text = "".join(e.get("text", "") for e in seen if e.get("requestId") == "list" and e["type"] == "output")
            records = [json.loads(line) for line in text.splitlines() if line.startswith("{")]
            self.assertEqual([(r["jobId"], r["status"]) for r in records], [(job["jobId"], "paused")])
            send({"requestId": "resume", "type": "run", "operation": "resume",
                  "parameters": {"jobId": job["jobId"]}})
            resumed_job, _ = until("resume", "job")
            self.assertEqual((resumed_job["jobId"], resumed_job["resumed"]), (job["jobId"], True))
            resumed, resume_events = until("resume")
            self.assertEqual(resumed["status"], "succeeded", resumed)
            self.assertGreater(max(event["progress"]["overallFraction"]
                for event in resume_events if event["type"] == "progress"), 0)
            send({"requestId": "dismiss-missing", "type": "run", "operation": "dismissUnfinishedWork",
                  "parameters": {"jobId": job["jobId"]}})
            self.assertEqual(until("dismiss-missing")[0]["status"], "failed")
        finally:
            process.stdin.close()
            process.wait(timeout=60)
            process.stdout.close()
        self.assertEqual({p: p.read_bytes() for p in library.rglob("*") if p.is_file()}, sources)
        if operation == "convert":
            self.assert_converted_library(library, sources)
        elif operation == "catalog":
            catalog = self.catalog_artifacts_for_source(library)
            albums = [album for part in catalog.glob("media_out_*.json")
                      for album in json.loads(part.read_text(encoding="utf-8"))]
            self.assertEqual(sum(len(album["Tracks"]) for album in albums), 12)
        else:
            repaired = list(self.output.rglob("*.flac"))
            self.assertEqual(len(repaired), 12)
            for path in repaired:
                self.assertEqual(vorbis_comments(path)[0].count(("CDTOC", "A+96+1234")), 1)
        self.assertEqual(self.job_records(env, "--all"), [])

    def test_audit_success_descriptors_and_companion_bytes(self):
        (self.source / "cover.png").write_bytes(self.image)
        self.convert()
        report = self.audit(self.destination())
        self.assertEqual(report["status"], "completed")
        self.assertEqual(report["counts"]["installedAudio"], 1)
        self.assertEqual(report["counts"]["installedCompanions"], 1)
        self.assertTrue(all(item["status"] == "installed" for item in report["files"]))
        self.assertFalse((self.destination() / ".conversion-in-progress").exists())
        resources = report["files"][0]["resources"]
        self.assertTrue(any(item["resource"] == "picture-descriptor" and item["status"] == "Preserved"
                            for item in resources))
        self.assertFalse(any(item["fatal"] for item in resources))
        self.convert(target="flac")
        flac = self.audit(self.destination("flac"))
        self.assertTrue(any(item["status"] == "Normalized" and "dimensions" in item["detail"]
                            for item in flac["files"][0]["resources"]))

    def test_mp3_taglib_preserves_repeated_date_values_without_sidecar(self):
        source_with_repeated_dates = add_vorbis_comments(
            self.plain, ["DATE=2020", "DATE=2021", "YEAR=2019"])
        self.track.write_bytes(source_with_repeated_dates)
        self.original_hash = hashlib.sha256(source_with_repeated_dates).digest()

        config = json.loads(self.config.read_text(encoding="utf-8"))
        config["MetadataSidecars"]["ConvertToMp3"] = "disabled"
        config_path = self.work / "taglib-no-sidecar-config.json"
        config_path.write_text(json.dumps(config), encoding="utf-8")

        self.convert(config=config_path)
        output = self.mp3()
        date_frames = [payload for frame_id, payload in id3_frames(output.read_bytes())
                       if frame_id == b"TDRC"]
        self.assertEqual(len(date_frames), 1)
        self.assertEqual(date_frames[0][0], 3, "TDRC should use the ID3v2.4 UTF-8 encoding")
        self.assertEqual(sorted(date_frames[0][1:].split(b"\0")), [b"2019", b"2020", b"2021"])
        self.assertFalse(Path(str(output) + ".flac-metadata").exists())
        report = self.audit(self.destination())
        self.assertEqual(report["status"], "completed")
        date_audit = [item for item in report["files"][0]["resources"]
                      if item["resource"] == "tags" and item["name"] == "date"]
        self.assertTrue(date_audit)
        self.assertFalse(any(item["fatal"] for item in date_audit))

    def test_mp3_taglib_replaces_ffmpeg_comment_encodedby_and_label_aliases(self):
        fields = ["TITLE=Fixture", "COMMENT=Note \u00e9", "ENCODEDBY=Encoder One",
                  "LABEL=Label One", "X_CUSTOM=Custom \u97f3"]
        source = replace_vorbis_comment_blocks(
            self.plain, [vorbis_comment_payload("Generated fixture",
                                               [field.encode("utf-8") for field in fields])])
        self.track.write_bytes(source)
        self.original_hash = hashlib.sha256(source).digest()
        self.convert(config=self.sidecar_config(ConvertToMp3="disabled"))

        frames = id3_frames(self.mp3().read_bytes())
        for frame_id, expected in ((b"TENC", b"Encoder One"), (b"TPUB", b"Label One")):
            self.assertEqual([payload for name, payload in frames if name == frame_id],
                             [b"\x03" + expected])
        comments = [payload for name, payload in frames if name == b"COMM"]
        self.assertEqual(len(comments), 1)
        self.assertEqual(comments[0][0], 3)
        self.assertEqual(comments[0][4:], b"\0Note \xc3\xa9")
        resources = self.audit(self.destination())["files"][0]["resources"]
        for key in ("comment", "encodedby", "label", "x_custom"):
            entries = [item for item in resources if item["resource"] == "tags" and item["name"] == key]
            self.assertEqual(len(entries), 1)
            self.assertEqual(entries[0]["status"], "Preserved")
        self.assertFalse(list(self.destination().glob("*.flac-metadata*")))

    def test_mp3_benign_alias_warnings_are_file_only_at_info(self):
        self.tag_issue_source(self.plain, [b"TITLE=Fixture", b"DESCRIPTION=Note", b"YEAR=2020"])
        result = self.convert("--log-level", "info", config=self.sidecar_config(ConvertToMp3="disabled"))
        detail = "Container tag-key alias changed; values are unchanged."
        self.assertNotIn(detail, result.stdout)
        self.assertIn(detail, self.session_log(result))
        resources = self.audit(self.destination())["files"][0]["resources"]
        for key in ("comment", "date"):
            self.assertTrue(any(item["name"] == key and item["status"] == "Normalized" and
                                detail in item["detail"] for item in resources), key)
        for protocol in ("out_time_us=", "progress=end", "total_size="):
            self.assertNotIn(protocol, result.stdout + self.session_log(result))
        self.assertRegex(result.stdout, r"Conversion overall: 1/1 files \(100%\), .* \[done\]")
        config = self.sidecar_config(ConvertToMp3="disabled")
        settings = json.loads(config.read_text(encoding="utf-8"))
        settings["LogLevel"] = 6
        config.write_text(json.dumps(settings), encoding="utf-8")
        result = self.convert("--overwrite", config=config)
        self.assertNotIn(detail, result.stdout + self.session_log(result))

    def test_mp3_taglib_preserves_repeated_comment_aliases_and_text_values(self):
        fields = ["TITLE=Fixture", "COMMENT=Note", "COMMENT=Note", "DESCRIPTION=Other note",
                  "ENCODEDBY=Encoder One", "ENCODEDBY=Encoder Two",
                  "LABEL=Label One", "LABEL=Label One", "LABEL=Label Two",
                  "X_CUSTOM=Value One", "X_CUSTOM=Value Two"]
        source = replace_vorbis_comment_blocks(
            self.plain, [vorbis_comment_payload("Generated fixture",
                                               [field.encode("utf-8") for field in fields])])
        self.track.write_bytes(source)
        self.original_hash = hashlib.sha256(source).digest()
        self.convert(config=self.sidecar_config(ConvertToMp3="disabled"))

        frames = id3_frames(self.mp3().read_bytes())
        for frame_id, expected in ((b"TENC", [b"Encoder One", b"Encoder Two"]),
                                   (b"TPUB", [b"Label One", b"Label One", b"Label Two"])):
            payloads = [payload for name, payload in frames if name == frame_id]
            self.assertEqual(len(payloads), 1)
            self.assertEqual(payloads[0][0], 3)
            self.assertEqual(payloads[0][1:].split(b"\0"), expected)
        comments = [payload[1:].split(b"\0")[1:] for name, payload in frames
                    if name == b"TXXX" and payload[1:].startswith(b"COMMENT\0")]
        self.assertEqual(comments, [[b"Note", b"Note", b"Other note"]])
        self.assertFalse(any(name == b"COMM" for name, _ in frames))
        resources = self.audit(self.destination())["files"][0]["resources"]
        self.assertFalse(any(item["fatal"] or item["status"] == "SidecarOnly" for item in resources))
        self.assertFalse(list(self.destination().glob("*.flac-metadata*")))

    def tag_issue_source(self, base, fields):
        source = replace_vorbis_comment_blocks(base, [vorbis_comment_payload("Generated fixture", fields)])
        self.track.write_bytes(source)
        self.original_hash = hashlib.sha256(source).digest()

    def test_cli_ask_tag_issues_stop_before_writing(self):
        self.tag_issue_source(self.plain, [b"TITLE=Fixture", b"COMPOSER=", b"GENRE=17"])
        result = self.convert(config=self.sidecar_config(ConvertToMp3="disabled"), success=False)
        self.assertIn("Tag issues: Empty tag values (1 file(s))", result.stdout)
        self.assertIn("Tag issues: Numeric genre (1 file(s))", result.stdout)
        self.assertIn("TagIssueResolution", result.stdout)
        self.assertNotIn("Conversion started:", result.stdout)
        self.assertNotIn(self.name, result.stdout)
        self.assertIn(self.name, self.session_log(result))
        self.assertFalse(self.destination().exists())

    def test_worker_applies_explicit_tag_issue_resolution(self):
        self.tag_issue_source(self.plain, [b"TITLE=Fixture", b"GENRE=17"])
        config = self.sidecar_config(ConvertToMp3="disabled")
        request = {
            "protocolVersion": 1,
            "requestId": "explicit-tag-resolution",
            "type": "run",
            "operation": "convert",
            "parameters": {
                "inputPath": str(self.source),
                "outputDirectory": str(self.output),
                "configPath": str(config),
                "target": "mp3",
                "tagIssueResolutions": {"numericGenre": "alternative"},
            },
        }
        env = os.environ.copy()
        env["LOCALAPPDATA"] = str(self.work / "local-app-data")
        result = subprocess.run(
            [str(ARGS.converter), "--worker"],
            input=json.dumps(request, ensure_ascii=False) + "\n",
            capture_output=True, text=True, encoding="utf-8", env=env, timeout=120)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        events = [json.loads(line) for line in result.stdout.splitlines()]
        completed = next(event for event in events
                         if event.get("requestId") == request["requestId"] and
                         event["type"] == "completed")
        self.assertEqual(completed["status"], "succeeded", (completed, result.stderr))
        frames = id3_frames(self.mp3().read_bytes())
        self.assertIn((b"TCON", b"\x03" + b"17"), frames)
        report = self.audit(self.destination())
        self.assertEqual(report["tagIssueResolutions"],
                         {"numericGenre": "Keep the numbers as written"})

    def test_worker_conversion_preview_does_not_write_outputs(self):
        config = self.sidecar_config(ConvertToMp3="disabled")
        request = {
            "protocolVersion": 1,
            "requestId": "conversion-preview",
            "type": "preview",
            "operation": "convert",
            "parameters": {
                "inputPath": str(self.source),
                "outputDirectory": str(self.output),
                "configPath": str(config),
                "target": "mp3",
            },
        }
        env = os.environ.copy()
        env["LOCALAPPDATA"] = str(self.work / "local-app-data")
        result = subprocess.run(
            [str(ARGS.converter), "--worker"],
            input=json.dumps(request, ensure_ascii=False) + "\n",
            capture_output=True, text=True, encoding="utf-8", env=env, timeout=120)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        events = [json.loads(line) for line in result.stdout.splitlines()]
        completed = next(event for event in events
                         if event.get("requestId") == request["requestId"] and
                         event["type"] == "completed")
        self.assertEqual(completed["status"], "succeeded", (completed, result.stderr))
        output = next(event["text"] for event in events if event["type"] == "output")
        self.assertIn("Conversion preview:", output)
        self.assertIn("Audio conversions: 1", output)
        self.assertFalse(self.output.exists())

    def test_cli_auto_applies_recommended_tag_issue_resolutions(self):
        self.tag_issue_source(self.fixture.read_bytes(), [
            b"TITLE=Fixture", b"COMPOSER=", b"GENRE=17", b"ARTIST=One\x00Two",
            b"REPLAYGAIN_TRACK_GAIN=-6.00 dB", b"DATE=2020-01-02T03:04"])
        settings = json.loads(self.sidecar_config(ConvertToMp3="disabled").read_text(encoding="utf-8"))
        settings["TagIssueResolution"] = "auto"
        config = self.work / "auto-tag-issues.json"
        config.write_text(json.dumps(settings), encoding="utf-8")
        result = self.convert(config=config)
        self.assertIn("Tag issues: Numeric genre (1 file(s)): Convert ID3v1 genre numbers to names", result.stdout)

        frames = id3_frames(self.mp3().read_bytes())
        text = {name: payload[1:].split(b"\0") for name, payload in frames if name.startswith(b"T")}
        self.assertEqual(text[b"TCON"], [b"Rock"])
        self.assertEqual(text[b"TPE1"], [b"One", b"Two"])
        self.assertEqual(text[b"TDRC"], [b"2020-01-02T03:04"])
        self.assertNotIn(b"TCOM", text)
        self.assertTrue(any(name == b"TXXX" and b"REPLAYGAIN_TRACK_GAIN" in payload.upper()
                            for name, payload in frames))
        report = self.audit(self.destination())
        self.assertEqual(report["status"], "completed")
        self.assertEqual(set(report["tagIssueResolutions"]),
                         {"emptyValues", "numericGenre", "embeddedNul", "flacOnlyBlocks", "replayGain"})
        resources = report["files"][0]["resources"]
        self.assertFalse(any(item["fatal"] for item in resources))
        for key in ("genre", "artist", "composer"):
            self.assertTrue(any(item["name"] == key and "tag-issue resolution" in item["detail"]
                                for item in resources), key)
        self.assertTrue(any(item["resource"] == "flac-block" and item["status"] == "SourceOnly" and
                            "tag-issue resolution" in item["detail"] for item in resources))

    def test_menu_tag_issue_choices_skip_or_stop_without_writing_affected_folders(self):
        affected = self.source / "numeric genre"
        affected.mkdir()
        (affected / "genre.flac").write_bytes(replace_vorbis_comment_blocks(
            self.fixture.read_bytes(), [vorbis_comment_payload("Generated fixture", [b"GENRE=17"])]))
        (affected / "cover.jpg").write_bytes(b"affected artwork")
        affected_hash = hashlib.sha256((affected / "genre.flac").read_bytes()).digest()
        libraries = [{"isActive": True, "mediaPath": str(self.source)}]

        stopped = self.legacy(libraries, MENU_CONVERT_MP3 + "4\n0\n")
        self.assertIn("Numeric genre (1 file(s))", stopped.stdout)
        self.assertIn("Stopped for tag issues. No action was started.", stopped.stdout)
        self.assertFalse((self.output / "converted-mp3").exists())

        result = self.legacy(libraries, MENU_CONVERT_MP3 + "3\nRUN\n")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("Files skipped by tag-issue choices: 1", result.stdout)
        self.assertTrue(self.mp3().exists())
        self.assertFalse((self.destination() / "numeric genre").exists())
        report = self.audit(self.destination())
        self.assertEqual(report["tagIssueResolutions"], {"numericGenre": "Skip the affected files"})
        self.assertEqual([Path(p) for p in report["skippedByTagIssue"]], [Path("numeric genre/genre.flac")])
        self.assertEqual(hashlib.sha256((affected / "genre.flac").read_bytes()).digest(), affected_hash)

    def test_failure_report_unique_folder_and_unattempted_companions(self):
        self.track.write_bytes(b"invalid audio")
        self.original_hash = hashlib.sha256(self.track.read_bytes()).digest()
        (self.source / "booklet.pdf").write_bytes(b"original")
        self.convert(success=False)
        failed = next((self.output / "converted-mp3").glob("ERROR_AUDIO_*"))
        report = self.audit(failed)
        self.assertEqual(report["errorType"], "AUDIO")
        self.assertEqual(report["counts"]["installedAudio"], 0)
        self.assertEqual([entry["status"] for entry in report["files"]], ["failed", "not-attempted"])
        self.assertTrue((failed / ".conversion-in-progress").is_dir())
        self.convert(success=False)
        self.assertEqual(len(list((self.output / "converted-mp3").glob("ERROR_AUDIO_*"))), 2)
        self.assertTrue(Path(str(failed) + "-1").is_dir())
        self.assertFalse(self.destination().exists())

    def test_failure_does_not_rename_preexisting_folder(self):
        self.destination().mkdir(parents=True)
        (self.destination() / "keep.txt").write_bytes(b"unrelated existing file")
        self.track.write_bytes(b"invalid audio")
        self.original_hash = hashlib.sha256(self.track.read_bytes()).digest()
        self.convert(success=False)
        self.assertTrue(self.destination().is_dir())
        self.assertEqual((self.destination() / "keep.txt").read_bytes(), b"unrelated existing file")
        self.assertEqual(self.audit(self.destination())["status"], "failed")
        self.assertFalse(list((self.output / "converted-mp3").glob("ERROR_*")))
        self.convert("--overwrite", success=False)
        self.assertEqual(self.audit(self.destination())["errorType"], "AUDIO")

    def test_reserved_state_filenames_block_without_writes(self):
        for reserved in ("conversion-audit.json", ".conversion-in-progress",
                         "CONVERSION-AUDIT.JSON", ".CONVERSION-IN-PROGRESS"):
            path = self.source / reserved
            path.write_bytes(b"original companion")
            for suffix in ("", os.sep):
                result = run(ARGS.converter, "convert", str(self.source) + suffix,
                             "--output-dir", self.output, "--config", self.config, "--to", "mp3")
                self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertFalse(self.output.exists(), result.stdout + result.stderr)
                self.assertEqual(path.read_bytes(), b"original companion")
                self.assertEqual(hashlib.sha256(self.track.read_bytes()).digest(), self.original_hash)
            path.unlink()

    def test_conversion_temporaries_in_source_block_before_writes(self):
        nested = self.source / "normalized-flac" / "previous" / "Album"
        nested.mkdir(parents=True)
        artifacts = (
            (self.source, ".afc-convert-123-456-7.flac", b""),
            (nested, ".afc-convert-123-456-7.flac", b"incomplete audio"),
            (nested, ".AFC-CONVERT-123-456-8.FLAC", self.plain),
            (nested, ".afc-convert-123-456-9.flac.input.flac", self.plain),
            (nested, ".afc-convert-123-456-10.flac.flac-metadata", b"recovery metadata"),
            (nested, ".afc-convert-123-456-11.json", b"{}"),
            (nested, ".afc-convert-123-456-12", b"unfinished companion"),
        )
        for target in ("flac", "mp3"):
            for index, (directory, name, content) in enumerate(artifacts):
                with self.subTest(target=target, artifact=name, directory=directory):
                    artifact = directory / name
                    artifact.write_bytes(content)
                    before = {path.relative_to(self.source): hashlib.sha256(path.read_bytes()).digest()
                              for path in self.source.rglob("*") if path.is_file()}
                    output = self.work / f"artifact-output-{target}-{index}"
                    try:
                        result = run(ARGS.converter, "convert", self.source, "--output-dir", output,
                                     "--config", self.config, "--to", target, "--overwrite")
                        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
                        self.assertIn("temporary conversion artifact", result.stdout + result.stderr)
                        self.assertIn(name, result.stdout + result.stderr)
                        self.assertIn("outside the source tree", result.stdout + result.stderr)
                        self.assertNotIn("Conversion started:", result.stdout + result.stderr)
                        self.assertFalse(output.exists())
                        after = {path.relative_to(self.source): hashlib.sha256(path.read_bytes()).digest()
                                 for path in self.source.rglob("*") if path.is_file()}
                        self.assertEqual(after, before)
                    finally:
                        artifact.unlink()

    def test_similar_temporary_names_remain_normal_source_files(self):
        names = (".afc-convert-recording.flac", ".afc-convert-123-456-.flac",
                 ".afc-convert-123-456-7-live.flac", ".afc-convert-123-456-7track.flac")
        for name in names:
            (self.source / name).write_bytes(self.fixture.read_bytes())
        companions = {".afc-convert-cover.txt": b"cover notes", ".hidden-note": b"album notes"}
        for name, content in companions.items():
            (self.source / name).write_bytes(content)
        before = {path.name: hashlib.sha256(path.read_bytes()).digest() for path in self.source.iterdir()}
        for target in ("flac", "mp3"):
            with self.subTest(target=target):
                self.convert(target=target)
                destination = self.destination(target)
                for name in names:
                    self.assertTrue((destination / Path(name).with_suffix("." + target)).is_file())
                for name, content in companions.items():
                    self.assertEqual((destination / name).read_bytes(), content)
                report = self.audit(destination)
                self.assertEqual(report["counts"]["installedAudio"], 1 + len(names))
                self.assertEqual(report["counts"]["installedCompanions"], len(companions))
                self.assertEqual({path.name: hashlib.sha256(path.read_bytes()).digest()
                                  for path in self.source.iterdir()}, before)

    def test_worker_conversion_preview_and_run_reject_source_temporaries(self):
        nested = self.source / "normalized-flac" / "previous"
        nested.mkdir(parents=True)
        artifact = nested / ".afc-convert-123-456-7.flac"
        artifact.write_bytes(b"incomplete audio")
        requests = [
            {"protocolVersion": 1, "requestId": f"{target}-{mode}", "type": mode,
             "operation": "convert",
             "parameters": {"inputPath": str(self.source), "outputDirectory": str(self.output),
                            "configPath": str(self.config), "target": target}}
            for target in ("flac", "mp3") for mode in ("preview", "run")
        ]
        result = subprocess.run(
            [str(ARGS.converter), "--worker"],
            input="".join(json.dumps(request) + "\n" for request in requests),
            capture_output=True, text=True, encoding="utf-8", timeout=30)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        events = [json.loads(line) for line in result.stdout.splitlines()]
        completed = {event["requestId"]: event for event in events if event["type"] == "completed"}
        self.assertEqual(set(completed), {request["requestId"] for request in requests})
        self.assertTrue(all(event["status"] == "failed" and event["exitCode"] != 0
                            for event in completed.values()), completed)
        self.assertEqual(result.stderr.count("temporary conversion artifact"), len(requests))
        self.assertNotIn("Conversion started:", result.stderr)
        self.assertFalse(self.output.exists())
        self.assertEqual(artifact.read_bytes(), b"incomplete audio")
        self.assertEqual(hashlib.sha256(self.track.read_bytes()).digest(), self.original_hash)

    def test_existing_marker_blocks_even_overwrite(self):
        self.destination().mkdir(parents=True)
        marker = self.destination() / ".conversion-in-progress"
        marker.mkdir()
        self.convert("--overwrite", success=False)
        self.assertTrue(marker.exists())
        self.assertFalse((self.destination() / "conversion-audit.json").exists())

    def test_audit_lists_skipped_audio(self):
        (self.source / "untouched.mp3").write_bytes(b"recognized audio extension")
        self.convert()
        report = self.audit(self.destination())
        self.assertEqual(report["skippedAudio"], ["untouched.mp3"])
        self.assertEqual(report["counts"]["skippedAudio"], 1)
        self.assertFalse((self.destination() / "untouched.mp3").exists())

    def test_malformed_comment_fails_preservation_before_install(self):
        original = self.fixture.read_bytes()
        self.track.write_bytes(original.replace(b"X_CUSTOM=", b"X_CUSTOM?", 1))
        self.original_hash = hashlib.sha256(self.track.read_bytes()).digest()
        self.convert(success=False)
        failed = next((self.output / "converted-mp3").glob("ERROR_PRESERVATION_*"))
        report = self.audit(failed)
        self.assertTrue(any(item["fatal"] for item in report["files"][0]["resources"]))
        self.assertFalse((failed / self.mp3().name).exists())
        self.assertFalse(list(failed.glob(".afc-convert-*")))

    @unittest.skipUnless(os.name == "nt", "Windows locked audit report replacement")
    def test_report_install_failure_is_not_success(self):
        self.convert()
        path = self.destination() / "conversion-audit.json"
        original = path.read_bytes()
        with deny_delete(path):
            result = self.convert("--overwrite", success=False)
        self.assertEqual(path.read_bytes(), original)
        self.assertTrue((self.destination() / ".conversion-in-progress").exists())
        self.assertIn("Conversion failed (IO)", result.stdout + result.stderr)
        self.assertFalse(list((self.output / "converted-mp3").glob("ERROR_*")))

    @unittest.skipUnless(os.name == "nt", "Windows component length limit")
    def test_rename_failure_reports_original_output_path(self):
        long_name = "L" * 245
        self.track.write_bytes(b"invalid audio")
        original = self.track.read_bytes()
        extendedOutput = "\\\\?\\" + str(self.output)
        result = self.legacy(
            [{"isActive": True, "mediaPath": str(self.source), "mediaName": long_name}],
            MENU_CONVERT_FLAC + "RUN\n",
            OutDirectory=extendedOutput)
        self.assertNotEqual(result.returncode, 0)
        directory = Path(extendedOutput) / "normalized-flac" / long_name
        self.assertTrue(directory.is_dir(), result.stdout + result.stderr)
        self.assertIn("Cannot mark failed output folder", result.stdout + result.stderr)
        self.assertIn("Output location: " + str(directory), result.stdout)
        self.assertEqual(self.audit(directory)["status"], "failed")
        self.assertTrue((directory / ".conversion-in-progress").exists())
        self.assertEqual(self.track.read_bytes(), original)
        shutil.rmtree(directory)

    def test_native_audit_negative_controls(self):
        if not ARGS.audit_checker:
            self.skipTest("Native audit checker not supplied")
        scratch = self.work / "native"
        scratch.mkdir()
        checked(ARGS.audit_checker, self.track, scratch)

    @unittest.skipUnless(os.name == "nt", "Windows sharing failure during companion copy")
    def test_copy_failure_marks_new_output_and_keeps_completed_audio(self):
        companion = self.source / "booklet.pdf"
        companion.write_bytes(b"original companion")
        with deny_delete(companion, share=0):
            self.convert(success=False)
        failed = next((self.output / "converted-mp3").glob("ERROR_COPY_*"))
        report = self.audit(failed)
        self.assertEqual(report["counts"]["installedAudio"], 1)
        self.assertEqual(report["counts"]["installedCompanions"], 0)
        self.assertTrue((failed / self.mp3().name).exists())
        self.assertEqual([item["status"] for item in report["files"]], ["installed", "failed"])
        self.assertEqual(companion.read_bytes(), b"original companion")
        self.assertFalse(list(failed.glob(".afc-convert-*")))

    def test_metadata_artwork_companions_and_quality(self):
        (self.source / "cover.png").write_bytes(self.image)
        (self.source / "booklet.pdf").write_bytes(b"disposable companion")
        (self.source / "album.cue").write_bytes(b"FILE source.flac WAVE")
        self.convert()
        output = self.probe(self.mp3())
        audio = next(stream for stream in output["streams"] if stream["codec_type"] == "audio")
        self.assertEqual((audio["codec_name"], audio["sample_rate"], audio["channels"]), ("mp3", "48000", 2))
        for key, expected in {"title": "Title \u97f3\u697d", "album": "Album", "comment": "Comment",
                              "track": "2/12", "X_CUSTOM": "Custom \u00e9"}.items():
            self.assertEqual(output["format"]["tags"][key], expected)
        self.assertEqual(Path(str(self.mp3()) + ".flac-metadata").read_bytes(), self.prefix)
        frames = id3_frames(self.mp3().read_bytes())
        pictures = [payload for name, payload in frames if name == b"APIC"]
        self.assertEqual(len(pictures), 2)
        for payload in pictures:
            self.assertEqual(payload[0], 3)  # UTF-8
            description_start = payload.index(b"\0", 1) + 2
            self.assertEqual(payload[payload.index(b"\0", description_start) + 1:], self.image)
        self.assertEqual(sorted(payload[payload.index(b"\0", 1) + 1] for payload in pictures), [3, 4])
        self.assertTrue(any(name == b"CHAP" for name, _ in frames))
        for companion in ("cover.png", "booklet.pdf", "album.cue"):
            self.assertEqual((self.destination() / companion).read_bytes(), (self.source / companion).read_bytes())
        high_size = self.mp3().stat().st_size
        self.convert("--overwrite", "--mp3-quality", "9")
        self.assertLess(self.mp3().stat().st_size, high_size)
        self.assertEqual(Path(str(self.mp3()) + ".flac-metadata").read_bytes(), self.prefix)
        self.assertFalse(list(self.output.glob(".afc-convert-*")))

    def test_flac_metadata_artwork_companions_and_relative_layout(self):
        nested = self.source / "album"
        nested.mkdir()
        track = nested / self.track.name
        self.track.rename(track)
        (nested / "cover.png").write_bytes(self.image)
        (nested / "album.cue").write_bytes(b"FILE source.flac WAVE")
        before = {p.relative_to(self.source): p.read_bytes()
                  for p in self.source.rglob("*") if p.is_file()}
        result = self.legacy(
            [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}],
            MENU_CONVERT_FLAC + "RUN\n")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assert_summary(result, "Completed", 1, "audio files", copied=2)
        self.assertIn(f"Processing album folder: {nested}", result.stdout)
        self.assertIn("Audio conversion finished; copying 2 unchanged files.", result.stdout)
        self.assertEqual({p.relative_to(self.source): p.read_bytes()
                          for p in self.source.rglob("*") if p.is_file()}, before)
        target = self.output / "normalized-flac" / "Library" / "album" / track.name
        output = self.probe(target)
        audio = next(s for s in output["streams"] if s["codec_type"] == "audio")
        self.assertEqual((audio["codec_name"], audio["sample_rate"], audio["bits_per_raw_sample"]),
                         ("flac", "44100", "16"))
        for key in ("title", "album", "comment", "track", "X_CUSTOM"):
            self.assertEqual(output["format"]["tags"][key], self.probe(track)["format"]["tags"][key])
        pictures = [payload for kind, payload in blocks(target.read_bytes())[0] if kind == 6]
        original_pictures = [payload for kind, payload in blocks(track.read_bytes())[0] if kind == 6]
        def picture_content(payload):
            mime_length = int.from_bytes(payload[4:8], "big")
            description_offset = 8 + mime_length
            description_length = int.from_bytes(payload[description_offset:description_offset + 4], "big")
            fields_end = description_offset + 4 + description_length
            return payload[:fields_end], payload[fields_end + 20:]
        self.assertEqual(sorted(map(picture_content, pictures)), sorted(map(picture_content, original_pictures)))
        self.assertEqual(Path(str(target) + ".flac-metadata").read_bytes(), self.prefix)

    def test_repair_integrity_proves_only_the_unframed_flac_suffix(self):
        source = self.work / "integrity-source"
        source.mkdir()
        track = source / "24-bit.flac"
        checked(ARGS.ffmpeg, "-v", "error", "-f", "lavfi", "-i",
                "sine=frequency=443:sample_rate=96000:duration=0.37",
                "-ac", "2", "-c:a", "flac", "-sample_fmt", "s32", "-bits_per_raw_sample", "24", track)
        pristine = track.read_bytes()
        expected_md5 = pristine[26:42].hex()
        self.assertNotEqual(int(expected_md5, 16), 0)
        track.write_bytes(pristine + bytes(4186))
        damaged_hash = hashlib.sha256(track.read_bytes()).digest()
        def verify_source():
            self.assertEqual(list(source.iterdir()), [track])
            self.assertEqual(hashlib.sha256(track.read_bytes()).digest(), damaged_hash)
        def dry(*flags):
            res = self.repair(source, "--dry-run", *flags)
            verify_source()
            return json.loads(next(s for s in res.stdout.splitlines() if s.startswith('{"schemaVersion"')))
        legacy = dry()
        self.assertEqual((legacy["schemaVersion"], legacy["findings"]), (2, []))
        detected = dry("--metadata-mode", "off", "--integrity-mode", "detect")
        finding, = detected["findings"]
        self.assertEqual((finding["rule"], finding["status"], finding["evidence"]["offset"],
                          finding["evidence"]["length"]), ("flac.trailing-data", "manual-review", len(pristine), 4186))
        self.assertEqual(detected["files"], [])
        res = self.repair(source, "--integrity-mode", "fix", "--rules", "flac.trailing-data")
        verify_source()
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        folder = self.output / "repaired-metadata" / source.name
        self.assertEqual((folder / track.name).read_bytes(), pristine)
        checked(ARGS.ffmpeg, "-nostdin", "-xerror", "-v", "error", "-i", folder / track.name, "-f", "null", "-")
        report = json.loads((folder / "repair-report.json").read_text(encoding="utf-8"))
        proof = report["files"][0]["proof"]
        self.assertEqual((proof["status"], proof["output"]["flacPcmMd5"]), ("passed", expected_md5))
        self.assertEqual(report["files"][0]["editRegions"], [{"offset": len(pristine), "length": 4186}])
        self.assertEqual(proof["originalFlacMd5"], expected_md5)
        self.assertEqual(proof["sourceFileSha256"], damaged_hash.hex())
        self.assertEqual(report["decodeChecks"], [])  # Mandatory proof is not an optional source survey.
        if ARGS.schema_checker:
            validated = run(ARGS.schema_checker, Path(__file__).resolve().parents[1] / "docs" / "schemas" /
                            "repair-report-v3.schema.json", "repair-report.json", cwd=folder)
            self.assertEqual(validated.returncode, 0, validated.stderr)
        res = self.repair(source, "--metadata-mode", "off", "--integrity-mode", "fix", "--decode-mode", "detect",
                          "--overwrite")
        verify_source()
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        console = res.stdout + res.stderr
        # The inspection decode is reused for the proof; FFmpeg's detail stays in the session log.
        self.assertIn("reusing the strict source decode from inspection", console)
        self.assertNotIn("strict source decode for", console)
        self.assertNotIn("[repair-decode]", console)
        report = json.loads((folder / "repair-report.json").read_bytes())
        self.assertEqual(report["status"], "completed")
        self.assertEqual(report["files"][0]["proof"]["output"]["flacPcmMd5"], expected_md5)
        if report["decodeChecks"][0]["strictDecode"] == "failed":
            self.assertEqual(next(f for f in report["findings"] if f["rule"] == "decode.strict")["status"],
                             "informational")

    def test_repair_integrity_does_not_replace_a_conflicting_pcm_digest(self):
        data = bytearray(self.plain)
        data[26] ^= 0x80
        self.track.write_bytes(data + bytes(4186))
        before = {p.relative_to(self.source): p.read_bytes() for p in self.source.rglob("*") if p.is_file()}
        result = self.repair(self.source, "--integrity-mode", "fix", "--rules", "flac.trailing-data")
        self.assertNotEqual(result.returncode, 0, result.stdout)
        folder = self.output / "repaired-metadata" / self.source.name
        self.assertFalse((folder / self.track.name).exists())
        report = json.loads((folder / "repair-report.json").read_text(encoding="utf-8"))
        self.assertEqual(report["repairedFiles"], 0)
        self.assertEqual(report["files"][0]["proof"]["status"], "refused")
        self.assertTrue((folder / ".repair-in-progress").exists())
        self.assertEqual({p.relative_to(self.source): p.read_bytes() for p in self.source.rglob("*") if p.is_file()}, before)

    def test_repair_integrity_never_uses_a_new_md5_to_authorize_a_suffix_trim(self):
        source = self.plain[:26] + bytes(16) + self.plain[42:] + bytes(4186)
        self.track.write_bytes(source)
        folder = self.output / "repaired-metadata" / self.source.name
        folder.mkdir(parents=True)
        existing = folder / self.name
        existing.write_bytes(b"existing destination")
        res = self.repair(self.source, "--integrity-mode", "fix", "--overwrite")
        self.assertNotEqual(res.returncode, 0)
        self.assertEqual(existing.read_bytes(), b"existing destination")
        self.assertEqual(self.track.read_bytes(), source)
        report = json.loads((folder / "repair-report.json").read_bytes())
        self.assertEqual(report["repairedFiles"], 0)
        self.assertNotIn("appliedRules", report["files"][0])
        self.assertEqual(report["files"][0]["proof"]["status"], "refused")
        self.assertTrue((folder / ".repair-in-progress").exists())

    def test_repair_integrity_mp3_diagnostics_and_container_selection_are_read_only(self):
        library = self.work / "diagnostics"
        library.mkdir()
        mp3 = library / "sample.mp3"
        checked(ARGS.ffmpeg, "-v", "error", "-f", "lavfi", "-i", "sine=frequency=790:duration=1",
                "-c:a", "libmp3lame", "-q:a", "3", mp3)
        clean = mp3.read_bytes()
        mp3.write_bytes(clean + b"unclassified suffix")
        (library / "looks-like.flac").write_bytes(clean)
        (library / "empty.mp3").write_bytes(b"")
        (library / "out-of-scope.wav").write_bytes(b"not an input to option 7")
        before = {p.name: hashlib.sha256(p.read_bytes()).digest() for p in library.iterdir()}
        for jobs in (1, 4):
            res = self.repair(library, "--metadata-mode", "off", "--integrity-mode", "fix",
                              "--container-mode", "detect", "--jobs", str(jobs), "--dry-run")
            self.assertEqual(res.returncode, 1)
            report = json.loads(res.stdout)
            self.assertEqual(report["inspectedFiles"], 3)
            found = {(f["source"], f["rule"]) for f in report["findings"]}
            self.assertEqual(found, {("sample.mp3", "mp3.trailing-data"), ("looks-like.flac", "container.mismatch"),
                                     ("empty.mp3", "container.empty")})
            self.assertEqual([item["source"] for item in report["files"] if item["action"] == "repair"],
                             ["sample.mp3"])
            self.assertEqual(report["decodeChecks"], [])
            self.assertEqual({p.name: hashlib.sha256(p.read_bytes()).digest() for p in library.iterdir()}, before)
            self.assertFalse(self.output.exists())

    def test_repair_integrity_removes_only_proven_mp3_edge_junk(self):
        library = self.work / "mp3-edges"
        library.mkdir()
        clean_path = self.work / "clean-cbr.mp3"
        checked(ARGS.ffmpeg, "-nostdin", "-v", "error", "-f", "lavfi", "-i",
                "sine=frequency=440:sample_rate=44100:duration=1", "-c:a", "libmp3lame",
                "-b:a", "128k", "-map_metadata", "-1", "-id3v2_version", "0", "-write_xing", "0",
                clean_path)
        clean = clean_path.read_bytes()
        leading = library / "leading.mp3"
        leading.write_bytes(b"junk" + clean)
        trailing = library / "trailing.mp3"
        trailer = id3v1(b"Preserved")
        trailing.write_bytes(clean + b"\x13\x00\x00\x00" + trailer)
        before = {path: hashlib.sha256(path.read_bytes()).digest() for path in (leading, trailing)}

        defaults_library = self.work / "mp3-edge-default"
        defaults_library.mkdir()
        default_track = defaults_library / "trailing.mp3"
        default_track.write_bytes(clean + b"\x13\x00\x00\x00")
        default_hash = hashlib.sha256(default_track.read_bytes()).digest()
        default_result = self.repair(defaults_library, "--dry-run", output=self.work / "mp3-edge-default-output")
        self.assertEqual(default_result.returncode, 0, default_result.stdout + default_result.stderr)
        default_report = json.loads(next(line for line in default_result.stdout.splitlines()
                                         if line.startswith('{"schemaVersion"')))
        self.assertEqual(default_report["schemaVersion"], 2)
        self.assertFalse(default_report["findings"])
        self.assertEqual(hashlib.sha256(default_track.read_bytes()).digest(), default_hash)

        disabled = self.repair(library, "--metadata-mode", "off", "--integrity-mode", "off",
                               "--container-mode", "detect", "--rules", "container.mismatch", "--dry-run",
                               output=self.work / "mp3-edge-disabled")
        self.assertEqual(disabled.returncode, 0, disabled.stdout + disabled.stderr)
        disabled_report = json.loads(next(line for line in disabled.stdout.splitlines()
                                          if line.startswith('{"schemaVersion"')))
        self.assertFalse(disabled_report["findings"])
        self.assertEqual({path: hashlib.sha256(path.read_bytes()).digest() for path in before}, before)
        self.assertFalse((self.work / "mp3-edge-disabled").exists())

        detected = self.repair(library, "--metadata-mode", "off", "--integrity-mode", "detect",
                               "--rules", "mp3.leading-data,mp3.trailing-data", "--dry-run",
                               output=self.work / "mp3-edge-detect")
        self.assertEqual(detected.returncode, 1, detected.stdout + detected.stderr)
        findings = json.loads(detected.stdout)["findings"]
        self.assertEqual({(item["source"], item["rule"]) for item in findings},
                         {("leading.mp3", "mp3.leading-data"), ("trailing.mp3", "mp3.trailing-data")})
        self.assertEqual({path: hashlib.sha256(path.read_bytes()).digest() for path in before}, before)
        self.assertFalse((self.work / "mp3-edge-detect").exists())

        fixed_output = self.work / "mp3-edge-fixed"
        fixed = self.repair(library, "--metadata-mode", "off", "--integrity-mode", "fix",
                            "--rules", "mp3.leading-data,mp3.trailing-data", output=fixed_output)
        self.assertEqual(fixed.returncode, 0, fixed.stdout + fixed.stderr)
        self.assertEqual({path: hashlib.sha256(path.read_bytes()).digest() for path in before}, before)
        folder = fixed_output / "repaired-metadata" / library.name
        self.assertEqual((folder / leading.name).read_bytes(), clean)
        self.assertEqual((folder / trailing.name).read_bytes(), clean + trailer)
        report = json.loads((folder / "repair-report.json").read_text(encoding="utf-8"))
        self.assertEqual(report["repairedFiles"], 2)
        self.assertEqual({item["rule"] for item in report["findings"]},
                         {"mp3.leading-data", "mp3.trailing-data"})
        for item in report["files"]:
            proof = item["proof"]
            self.assertEqual(proof["status"], "passed")
            self.assertEqual(proof["source"]["pcmSha256"], proof["output"]["pcmSha256"])
            checked(ARGS.ffmpeg, "-nostdin", "-xerror", "-v", "error", "-i",
                    folder / Path(item["source"]).name, "-f", "null", "-")
        trailing_proof = next(item["proof"] for item in report["files"] if item["source"] == "trailing.mp3")
        self.assertTrue(trailing_proof["source"]["partialPcm"])

    def test_repair_integrity_refuses_mp3_prefix_removal_before_gapless_carrier(self):
        library = self.work / "mp3-vbr-prefix"
        library.mkdir()
        track = library / "vbr.mp3"
        checked(ARGS.ffmpeg, "-nostdin", "-v", "error", "-f", "lavfi", "-i",
                "sine=frequency=440:sample_rate=44100:duration=1", "-c:a", "libmp3lame",
                "-q:a", "3", "-map_metadata", "-1", "-id3v2_version", "0", track)
        original = track.read_bytes()
        track.write_bytes(b"junk" + original)
        before = hashlib.sha256(track.read_bytes()).digest()
        result = self.repair(library, "--metadata-mode", "off", "--integrity-mode", "fix",
                             "--rules", "mp3.leading-data", "--dry-run",
                             output=self.work / "mp3-vbr-prefix-output")
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        report = json.loads(result.stdout)
        finding = next(item for item in report["findings"] if item["rule"] == "mp3.leading-data")
        self.assertEqual(finding["proofStatus"], "refused")
        self.assertIn("gapless presentation", finding["detail"])
        self.assertEqual(hashlib.sha256(track.read_bytes()).digest(), before)
        self.assertFalse((self.work / "mp3-vbr-prefix-output").exists())

    def test_repair_integrity_fills_only_missing_md5(self):
        pristine = self.plain
        missing = pristine[:26] + bytes(16) + pristine[42:]
        self.track.write_bytes(missing)
        result = self.repair(self.source, "--integrity-mode", "fix", "--rules", "flac.fill-md5")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(self.track.read_bytes(), missing)
        folder = self.output / "repaired-metadata" / self.source.name
        self.assertEqual((folder / self.track.name).read_bytes(), pristine)
        proof = json.loads((folder / "repair-report.json").read_text(encoding="utf-8"))["files"][0]["proof"]
        self.assertEqual(proof["source"]["pcmSha256"], proof["output"]["pcmSha256"])

    def test_repair_integrity_proves_streaminfo_and_seek_fields_without_changing_frames(self):
        source = self.plain
        meta, audio = blocks(source)
        block = int.from_bytes(source[8:10], "big")
        point = struct.pack(">QQH", 0, 0, block)
        # Insert a first-frame seek point so restoring the file is independently checkable byte-for-byte.
        pristine = (source[:42] + b"\x03\0\0\x12" + point + source[42:])
        self.assertGreater(len(meta), 1)
        damaged = bytearray(pristine)
        damaged[8:10] = (block - 1).to_bytes(2, "big")
        damaged[12:15] = b"\0\0\x01"
        damaged[25] ^= 1
        damaged[61] = 1  # offset in the seek point; the sample number still identifies the first frame
        self.track.write_bytes(damaged)
        res = self.repair(self.source, "--metadata-mode", "off", "--integrity-mode", "fix")
        self.assertEqual(self.track.read_bytes(), damaged)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        folder = self.output / "repaired-metadata" / self.source.name
        self.assertEqual((folder / self.name).read_bytes(), pristine)
        report = json.loads((folder / "repair-report.json").read_bytes())
        self.assertEqual({f["rule"] for f in report["findings"]},
                         {"flac.total-samples", "flac.block-bounds", "flac.frame-sizes", "flac.seek-target"})
        self.assertTrue(all(f["status"] == "repaired" for f in report["findings"]))
        self.assertTrue(all(p["offset"] + p["length"] <= audio + 22 for p in report["files"][0]["editRegions"]))
        recheck = self.repair(folder, "--integrity-mode", "detect", "--dry-run", output=self.work / "recheck")
        self.assertEqual(recheck.returncode, 0, recheck.stdout + recheck.stderr)
        self.assertEqual(json.loads(recheck.stdout)["findings"], [])

    def test_repair_integrity_detect_only_metadata_does_not_contribute_edits(self):
        tagged = add_vorbis_comments(self.plain, ["EXTRA=kept", "EXTRA=kept"])
        missing = tagged[:26] + bytes(16) + tagged[42:]
        for mode in ("detect", "fix"):
            self.track.write_bytes(missing)
            root = self.work / mode
            result = self.repair(self.source, "--metadata-mode", mode, "--integrity-mode", "fix", output=root)
            self.assertEqual(result.returncode, 1 if mode == "detect" else 0, result.stdout + result.stderr)
            self.assertEqual(self.track.read_bytes(), missing)
            folder = root / "repaired-metadata" / self.source.name
            output = (folder / self.name).read_bytes()
            self.assertEqual(output.count(b"EXTRA=kept"), 2 if mode == "detect" else 1)
            self.assertEqual(output[26:42], tagged[26:42])
            self.assertEqual(output[blocks(output)[1]:], tagged[blocks(tagged)[1]:])
            report = json.loads((folder / "repair-report.json").read_bytes())
            self.assertEqual(report["files"][0]["proof"]["status"], "passed")

    def test_repair_clean_library_publishes_reports_without_copying_audio(self):
        self.track.write_bytes(self.repair_fixture.read_bytes())
        before = {path.relative_to(self.source): path.read_bytes()
                  for path in self.source.rglob("*") if path.is_file()}
        result = self.repair()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        target = self.output / "repaired-metadata" / self.source.name
        report = json.loads((target / "repair-report.json").read_text(encoding="utf-8"))
        self.assertEqual(report["status"], "no-repairs-needed")
        self.assertEqual(report["repairedFiles"], 0)
        self.assertEqual(report["files"], [])
        self.assertEqual(report["findings"], [])
        self.assertIn("Run status: no-repairs-needed",
                      (target / "repair-summary.html").read_text(encoding="utf-8"))
        self.assertEqual({path.name for path in target.iterdir()},
                         {"repair-report.json", "repair-summary.html"})
        self.assertEqual({path.relative_to(self.source): path.read_bytes()
                          for path in self.source.rglob("*") if path.is_file()}, before)

    def test_worker_file_errors_identify_source_paths_for_quick_repair(self):
        library = self.work / "failed sources"
        library.mkdir()
        failed_track = library / "broken.flac"
        failed_track.write_bytes(b"invalid FLAC audio")
        before = failed_track.read_bytes()
        for operation in ("convert", "catalog"):
            parameters = {"inputPath": str(library), "configPath": str(self.config),
                          "outputDirectory": str(self.work / (operation + "-errors")), "continueOnError": True,
                          "jobs": 1}
            if operation == "convert":
                parameters["target"] = "flac"
            request = {"protocolVersion": 1, "requestId": "failed-tracks", "type": "run",
                       "operation": operation, "parameters": parameters}
            result = subprocess.run([str(ARGS.converter), "--worker"], input=json.dumps(request) + "\n",
                                    capture_output=True, text=True, encoding="utf-8", timeout=180,
                                    env=self.job_environment())
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            events = [json.loads(line) for line in result.stdout.splitlines()]
            completed = next(e for e in events if e["type"] == "completed")
            self.assertTrue(any(d["code"] == ("conversion-file-failed" if operation == "convert" else "catalog-track-failed")
                                and Path(d["path"]).resolve() == failed_track.resolve()
                                for d in completed.get("diagnostics", [])), events)
        self.assertEqual(failed_track.read_bytes(), before)

    def test_worker_repair_paths_select_files_and_albums_and_survive_resume(self):
        library = self.work / "selected repair"
        album = library / "album"
        unrelated = library / "other"
        album.mkdir(parents=True)
        unrelated.mkdir()
        data = add_vorbis_comments(self.repair_fixture.read_bytes(), ["CDTOC=A+96+1234", "CDTOC=A+96+1234"])
        for path in (album / "first.flac", album / "second.flac", unrelated / "third.flac"):
            path.write_bytes(data)
        (library / "unsupported.wav").write_bytes(b"unsupported selected file")
        before = {p: p.read_bytes() for p in library.rglob("*") if p.is_file()}

        def request(parameters, mode="run", environment=None):
            payload = {"protocolVersion": 1, "requestId": "selected", "type": mode, "operation": "repair",
                       "parameters": {"inputPath": str(library), "configPath": str(self.config),
                                      "outputDirectory": str(self.output), "jobs": 1, **parameters}}
            result = subprocess.run([str(ARGS.converter), "--worker"], input=json.dumps(payload) + "\n",
                                    capture_output=True, text=True, encoding="utf-8", timeout=180,
                                    env=environment or self.job_environment())
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            events = [json.loads(line) for line in result.stdout.splitlines()]
            terminal = next(e for e in events if e.get("requestId") == "selected" and e["type"] in ("error", "completed"))
            return events, terminal

        for repair_paths in ([], ["../outside.flac"], ["album\\first.flac"], ["missing.flac"],
                             [str(album / "first.flac")], ["unsupported.wav"],
                             ["album/first.flac", "album/first.flac"]):
            _, terminal = request({"repairPaths": repair_paths}, "preview")
            self.assertTrue(terminal["type"] == "error" or terminal["status"] == "failed", terminal)
        _, terminal = request({"repairPaths": ["album"], "excludedFolders": ["album"]}, "preview")
        self.assertEqual(terminal["status"], "failed", terminal)
        events, terminal = request({"repairPaths": ["album/first.flac"]})
        self.assertEqual(terminal["status"], "succeeded", events)
        self.assertIn("repair.paths.v1", events[0]["features"])
        target = self.output / "repaired-metadata" / library.name
        report = json.loads((target / "repair-report.json").read_text(encoding="utf-8"))
        self.assertEqual(report["inspectedFiles"], 1)
        self.assertEqual(report["pathSelection"], {"paths": ["album/first.flac"], "unselectedFilesInspected": False})
        self.assertIn("selected file/album paths", (target / "repair-summary.html").read_text(encoding="utf-8"))
        self.assertEqual((target / "album" / "second.flac").read_bytes(), data, "unselected companion is not repaired")
        self.assertFalse((target / "other").exists())
        self.assertEqual(vorbis_comments(target / "album" / "first.flac")[0].count(("CDTOC", "A+96+1234")), 1)

        output = self.work / "selected-album-output"
        _, terminal = request({"repairPaths": ["album"], "outputDirectory": str(output)},
                              environment=self.job_environment(PAUSE_AFTER_ITEMS=1))
        self.assertEqual(terminal["status"], "paused", terminal)
        env = self.job_environment()
        [record] = self.job_records(env)
        self.assertEqual(record["invocation"]["parameters"]["repairPaths"], ["album"])
        resumed = run(ARGS.converter, "resume", record["jobId"], env=env)
        self.assertEqual(resumed.returncode, 0, resumed.stdout + resumed.stderr)
        album_report = json.loads((output / "repaired-metadata" / library.name / "repair-report.json")
                                  .read_text(encoding="utf-8"))
        self.assertEqual(album_report["inspectedFiles"], 2)
        self.assertFalse((output / "repaired-metadata" / library.name / "other").exists())
        self.assertEqual({p: p.read_bytes() for p in library.rglob("*") if p.is_file()}, before)

    def test_repair_removes_only_identical_cdtoc_comments_without_reencoding(self):
        toc = "CDTOC=C+96+14AD7+1EE3E+2547E"
        self.track.write_bytes(add_vorbis_comments(
            self.repair_fixture.read_bytes(), [toc, "cdtoc=" + toc.split("=", 1)[1]]))
        source_before = self.track.read_bytes()
        source_blocks, source_audio_offset = blocks(source_before)
        result = self.repair()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

        target = self.output / "repaired-metadata" / self.source.name / self.track.name
        self.assertTrue(target.is_file())
        self.assertEqual(self.track.read_bytes(), source_before)
        repaired = target.read_bytes()
        target_blocks, target_audio_offset = blocks(repaired)
        self.assertEqual(source_before[source_audio_offset:], repaired[target_audio_offset:])
        self.assertEqual([(kind, payload) for kind, payload in source_blocks if kind not in (1, 4)],
                         [(kind, payload) for kind, payload in target_blocks if kind not in (1, 4)])
        source_tags = [tag for kind, payload in source_blocks if kind == 4
                       for tag in parse_vorbis_comments(payload)]
        target_tags = [tag for kind, payload in target_blocks if kind == 4
                       for tag in parse_vorbis_comments(payload)]
        self.assertEqual(sum(tag.lower().startswith("cdtoc=") for tag in source_tags), 2)
        self.assertEqual(sum(tag.lower().startswith("cdtoc=") for tag in target_tags), 1, target_tags)
        self.assertEqual([tag for tag in source_tags if not tag.lower().startswith("cdtoc=")],
                         [tag for tag in target_tags if not tag.lower().startswith("cdtoc=")])
        report = json.loads((target.parent / "repair-report.json").read_text(encoding="utf-8"))
        self.assertEqual(report["status"], "completed")
        self.assertEqual(report["repairedFiles"], 1)
        self.assertEqual(report["schemaVersion"], 2)
        self.assertEqual([(item["rule"], item["status"], item["count"]) for item in report["findings"]],
                         [("flac.duplicate-comments", "repaired", 1)])

    def test_repair_reports_conflicting_or_joined_cdtoc_without_editing(self):
        conflict = self.work / "conflicting"
        conflict.mkdir()
        source = conflict / "conflict.flac"
        source.write_bytes(add_vorbis_comments(self.repair_fixture.read_bytes(),
                                               ["CDTOC=A+96+1234", "CDTOC=B+96+5678"]))
        original = source.read_bytes()
        result = self.repair(source=conflict)
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        report_path = self.output / "repaired-metadata" / conflict.name / "repair-report.json"
        report = json.loads(report_path.read_text(encoding="utf-8"))
        self.assertEqual(report["status"], "completed-with-findings")
        self.assertEqual([(item["rule"], item["status"]) for item in report["findings"]],
                         [("flac.duplicate-comments", "manual-review")])
        summary = (report_path.parent / "repair-summary.html").read_text(encoding="utf-8")
        self.assertIn("conflict.flac</strong><br>Not changed (needs manual review):", summary)
        self.assertIn("FLAC: duplicate tag values (review only)", summary)
        self.assertNotIn("Fixed and verified", summary)
        self.assertEqual(source.read_bytes(), original)
        self.assertFalse((report_path.parent / source.name).exists())

        joined = self.work / "joined"
        joined.mkdir()
        joined_source = joined / "joined.flac"
        joined_source.write_bytes(add_vorbis_comments(self.repair_fixture.read_bytes(),
                                                      ["CDTOC=A+96+1234;B+96+5678"]))
        joined_result = self.repair(source=joined, output=self.work / "joined-output")
        self.assertNotEqual(joined_result.returncode, 0, joined_result.stdout + joined_result.stderr)
        joined_report = json.loads((self.work / "joined-output" / "repaired-metadata" / "joined" /
                                    "repair-report.json").read_text(encoding="utf-8"))
        self.assertEqual(joined_report["findings"][0]["status"], "manual-review")
        self.assertEqual(joined_source.read_bytes(),
                         add_vorbis_comments(self.repair_fixture.read_bytes(), ["CDTOC=A+96+1234;B+96+5678"]))

    def test_repair_rules_fix_flac_metadata_and_keep_audio_bytes(self):
        metadata, audio_offset = blocks(add_vorbis_comments(self.repair_fixture.read_bytes(), ["EMPTYTAG="]))
        data = add_vorbis_comments(self.repair_fixture.read_bytes(), ["EMPTYTAG="])
        seek = struct.pack(">QQH", 0, 0, 1024)
        bad_seek = struct.pack(">QQH", 4096, 0, 1024) + struct.pack(">QQH", 1024, 0, 1024)
        jpeg_path = self.work / "cover.jpg"
        checked(ARGS.ffmpeg, "-v", "error", "-f", "lavfi", "-i", "color=blue:size=20x12", "-frames:v", "1",
                "-pix_fmt", "yuvj420p", jpeg_path)
        jpeg = jpeg_path.read_bytes()
        updated = []
        for kind, payload in metadata:
            if kind == 3 and payload == seek:
                payload = bad_seek
            elif kind == 6 and b"Back" in payload:
                payload = picture(self.image, 4, "Back", mime=b"image/jpeg", descriptor=(1, 1, 8))
            elif kind == 6:
                payload = picture(jpeg, 3, "Front", mime=b"image/jpeg", descriptor=(0, 0, 0))
            updated.append((kind, payload))
        flac = b"fLaC" + b"".join(bytes([kind | (128 if index == len(updated) - 1 else 0)]) +
                                  len(payload).to_bytes(3, "big") + payload
                                  for index, (kind, payload) in enumerate(updated))
        audio = data[audio_offset:]
        leading = id3v23([(b"TALB", b"\x00Album"), (b"TRCK", b"\x002")])
        self.track.write_bytes(leading + flac + audio + id3v1(album=b"Album"))
        source_before = self.track.read_bytes()

        review = self.source / "review"
        review.mkdir()
        unrelated = review / "different.flac"
        unrelated.write_bytes(self.repair_fixture.read_bytes() + id3v1(title=b"Different title"))
        unrelated_before = unrelated.read_bytes()

        result = self.repair()
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertEqual(self.track.read_bytes(), source_before)
        self.assertEqual(unrelated.read_bytes(), unrelated_before)
        target = self.output / "repaired-metadata" / self.source.name / self.track.name
        self.assertTrue(target.exists(), result.stdout + result.stderr)
        repaired = target.read_bytes()
        _, flac_offset = parse_id3v23(repaired)
        target_blocks, target_audio_offset = blocks(repaired[flac_offset:])
        self.assertEqual(repaired[flac_offset + target_audio_offset:], audio)
        self.assertNotIn(bad_seek, [payload for _, payload in target_blocks])
        self.assertIn((1, bytes(len(bad_seek))), target_blocks)
        self.assertNotIn(b"image/jpeg", b"".join(payload for kind, payload in target_blocks
                                                 if kind == 6 and b"Back" in payload))
        self.assertIn(picture(self.image, 4, "Back", descriptor=None),
                      [payload for kind, payload in target_blocks if kind == 6])
        self.assertIn(picture(jpeg, 3, "Front", mime=b"image/jpeg", descriptor=(20, 12, 24)),
                      [payload for kind, payload in target_blocks if kind == 6])
        tags = [tag for kind, payload in target_blocks if kind == 4 for tag in parse_vorbis_comments(payload)]
        self.assertNotIn("EMPTYTAG=", tags)
        self.assertEqual((self.output / "repaired-metadata" / self.source.name / "review" / unrelated.name).read_bytes(),
                         unrelated_before)

        report = json.loads((target.parent / "repair-report.json").read_text(encoding="utf-8"))
        findings = {(item["source"].replace("\\", "/"), item["rule"], item["status"]) for item in report["findings"]}
        for rule in ("flac.trailing-tags", "flac.empty-comments",
                     "flac.picture-descriptor", "flac.invalid-seektable"):
            self.assertIn((self.track.name, rule, "repaired"), findings)
        self.assertIn((self.track.name, "flac.leading-id3", "manual-review"), findings)
        self.assertIn(("review/different.flac", "flac.trailing-tags", "manual-review"), findings)

        again = self.repair(target.parent, output=self.work / "second")
        self.assertEqual(again.returncode, 1, again.stdout + again.stderr)
        second = json.loads((self.work / "second" / "repaired-metadata" / target.parent.name /
                             "repair-report.json").read_text(encoding="utf-8"))
        self.assertEqual(second["repairedFiles"], 0)

    def test_repair_keeps_leading_id3_with_track_total_or_different_artwork(self):
        flac = self.repair_fixture.read_bytes()
        other_image = self.image + b"extra"
        cases = {
            "total.flac": [(b"TALB", b"\x00Album"), (b"TRCK", b"\x002/13")],
            "artwork.flac": [(b"TALB", b"\x00Album"), (b"APIC", b"\x00image/png\x00\x03\x00" + other_image)],
            "back-cover.flac": [(b"TALB", b"\x00Album"),
                                (b"APIC", b"\x00image/png\x00\x04Different\x00" + self.image)],
            "same.flac": [(b"TALB", b"\x00Album"),
                          (b"APIC", b"\x00image/png\x00\x03" + "Front \u97f3".encode("utf-8") +
                           b"\x00" + self.image)],
        }
        self.track.unlink()
        for name, frames in cases.items():
            (self.source / name).write_bytes(id3v23(frames) + flac)

        result = self.repair(self.source, "--rules", "flac.leading-id3")
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        report_path = self.output / "repaired-metadata" / self.source.name / "repair-report.json"
        report = json.loads(report_path
                            .read_text(encoding="utf-8"))
        findings = {(item["source"], item["status"]) for item in report["findings"]
                    if item["rule"] == "flac.leading-id3"}
        self.assertEqual(findings, {("total.flac", "manual-review"), ("artwork.flac", "manual-review"),
                                    ("back-cover.flac", "manual-review"), ("same.flac", "repaired")})
        self.assertEqual((self.output / "repaired-metadata" / self.source.name / "same.flac").read_bytes(), flac)
        self.assertTrue((self.output / "repaired-metadata" / self.source.name / "back-cover.flac")
                        .read_bytes().startswith(b"ID3"))

    def test_repair_keeps_conflicting_id3v1_genre_and_preserves_source(self):
        self.track.unlink()
        plain = self.work / "plain.mp3"
        checked(ARGS.ffmpeg, "-v", "error", "-f", "lavfi", "-i", "sine=duration=1",
                "-c:a", "libmp3lame", "-id3v2_version", "0", "-map_metadata", "-1", plain)
        audio = plain.read_bytes()
        v1 = id3v1(b"Song", genre=17)
        source = self.source / "song.mp3"
        source.write_bytes(id3v23([(b"TIT2", b"\x00Song"), (b"TIT2", b"\x00Song"),
                                   (b"TCON", b"\x00Classical")]) + audio + v1)
        original = source.read_bytes()

        result = self.repair(self.source, "--rules", "mp3.duplicate-frames,mp3.redundant-id3v1")
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        target = self.output / "repaired-metadata" / self.source.name / source.name
        self.assertTrue(target.read_bytes().endswith(v1))
        self.assertEqual(source.read_bytes(), original)
        report = json.loads((target.parent / "repair-report.json").read_text(encoding="utf-8"))
        self.assertIn(("mp3.redundant-id3v1", "manual-review"),
                      {(item["rule"], item["status"]) for item in report["findings"]})

    def test_combined_id3_text_and_duplicate_frame_fixes_are_reverified(self):
        self.track.unlink()
        plain = self.work / "plain.mp3"
        checked(ARGS.ffmpeg, "-v", "error", "-f", "lavfi", "-i", "sine=duration=1",
                "-c:a", "libmp3lame", "-id3v2_version", "0", "-map_metadata", "-1", plain)
        audio = plain.read_bytes()
        frames = [(b"TIT2", b"\x03Song"),
                  (b"TIT2", b"\x02" + "Song".encode("utf-16-be"))]
        source = self.source / "song.mp3"
        original = id3v23(frames, padding=64) + audio
        source.write_bytes(original)

        result = self.repair(self.source, "--rules", "mp3.text-encoding,mp3.duplicate-frames")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        target = self.output / "repaired-metadata" / self.source.name / source.name
        repaired = target.read_bytes()
        output_frames, end = parse_id3v23(repaired)
        self.assertEqual(output_frames, [(b"TIT2", b"\x01\xff\xfe" + "Song".encode("utf-16-le"))])
        self.assertEqual(end, len(id3v23(frames, padding=64)))
        self.assertEqual(repaired[end:], audio)
        self.assertEqual(source.read_bytes(), original)

    def test_id3_text_encoding_rolls_back_when_tag_growth_would_shift_chapter_offsets(self):
        self.track.unlink()
        plain = self.work / "plain.mp3"
        checked(ARGS.ffmpeg, "-v", "error", "-f", "lavfi", "-i", "sine=duration=1",
                "-c:a", "libmp3lame", "-id3v2_version", "0", "-map_metadata", "-1", plain)
        audio = plain.read_bytes()
        chapter = b"chapter1\0" + struct.pack(">IIII", 0, 1000, 0, 0)
        frames = [(b"TIT2", b"\x03A title that expands when encoded as UTF-16"),
                  (b"CHAP", chapter)]
        audio_offset = len(id3v23(frames))
        frames[1] = (b"CHAP", b"chapter1\0" +
                     struct.pack(">IIII", 0, 1000, audio_offset, audio_offset + len(audio)))
        original = id3v23(frames) + audio
        source = self.source / "song.mp3"
        source.write_bytes(original)

        result = self.repair(self.source, "--rules", "mp3.text-encoding")
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertEqual(source.read_bytes(), original)
        report_path = self.output / "repaired-metadata" / self.source.name / "repair-report.json"
        report = json.loads(report_path.read_text(encoding="utf-8"))
        self.assertIn(("mp3.text-encoding", "manual-review"),
                      {(item["rule"], item["status"]) for item in report["findings"]},
                      report["findings"])
        self.assertIn("preserve audio offsets",
                      next(item["detail"] for item in report["findings"]
                           if item["rule"] == "mp3.text-encoding"))

    def test_repair_rules_fix_mp3_tags_and_keep_audio_bytes(self):
        audio_path = self.work / "plain.mp3"
        checked(ARGS.ffmpeg, "-v", "error", "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=44100:duration=1",
                "-c:a", "libmp3lame", "-b:a", "128k", "-map_metadata", "-1", "-id3v2_version", "0",
                "-write_xing", "0", audio_path)
        audio = audio_path.read_bytes()
        apic = b"\x00image/jpeg\x00\x03\x00" + self.image
        frames = [(b"TIT2", b"\x00Song"), (b"TPE1", b"\x03Art\xc3\xa9"), (b"TALB", b"\x00Album"),
                  (b"TALB", b"\x00Album"), (b"TCOM", b"\x00"), (b"APIC", apic)]
        album = self.source / "album"
        album.mkdir()
        track = album / "song.mp3"
        track.write_bytes(id3v23(frames) + audio + id3v1(b"Song", b"Art\xe9", b"Album"))
        other = album / "other.mp3"
        other.write_bytes(audio + id3v1(b"Only in ID3v1"))
        before = {path: path.read_bytes() for path in (track, other)}

        result = self.repair(self.source, "--rules",
                             "mp3.duplicate-frames,mp3.empty-frames,mp3.text-encoding,mp3.picture-mime,"
                             "mp3.redundant-id3v1")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual({path: path.read_bytes() for path in (track, other)}, before)
        output = self.output / "repaired-metadata" / self.source.name / "album"
        self.assertEqual((output / "other.mp3").read_bytes(), before[other])
        repaired = (output / "song.mp3").read_bytes()
        repaired_frames, end = parse_id3v23(repaired)
        self.assertEqual(end, len(id3v23(frames)))
        self.assertEqual(repaired[end:], audio)
        self.assertEqual(repaired_frames, [
            (b"TIT2", b"\x00Song"), (b"TPE1", b"\x01\xff\xfe" + "Art\u00e9".encode("utf-16-le")),
            (b"TALB", b"\x00Album"), (b"APIC", b"\x00image/png\x00\x03\x00" + self.image)])
        report = json.loads((output.parent / "repair-report.json").read_text(encoding="utf-8"))
        self.assertEqual(report["repairedFiles"], 1)
        self.assertEqual({rule["rule"] for item in report["files"] for rule in item.get("appliedRules", [])},
                         {"mp3.duplicate-frames", "mp3.empty-frames", "mp3.text-encoding",
                          "mp3.picture-mime", "mp3.redundant-id3v1"})

        rejected = self.repair(self.source, "--rules", "mp3.unknown")
        self.assertNotEqual(rejected.returncode, 0)
        self.assertIn("unknown repair rule", rejected.stdout + rejected.stderr)

    def test_repair_keeps_id3v1_by_default_and_removes_only_when_requested(self):
        self.track.unlink()
        plain = self.work / "plain.mp3"
        checked(ARGS.ffmpeg, "-v", "error", "-f", "lavfi", "-i", "sine=duration=1",
                "-c:a", "libmp3lame", "-id3v2_version", "0", "-map_metadata", "-1", plain)
        audio = plain.read_bytes()
        v1 = id3v1(b"Song")
        track = self.source / "song.mp3"
        track.write_bytes(id3v23([(b"TIT2", b"\x00Song"), (b"TIT2", b"\x00Song")]) + audio + v1)
        original = track.read_bytes()

        result = self.repair()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        target = self.output / "repaired-metadata" / self.source.name / track.name
        self.assertTrue(target.read_bytes().endswith(v1))
        self.assertEqual(track.read_bytes(), original)
        _, end = parse_id3v23(target.read_bytes())
        self.assertEqual(target.read_bytes()[end:-128], audio)

        output = self.work / "opt-in"
        result = self.repair(self.source, "--remove-id3v1", output=output)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        target = output / "repaired-metadata" / self.source.name / track.name
        _, end = parse_id3v23(target.read_bytes())
        self.assertEqual(target.read_bytes()[end:], audio)

    def test_repair_id3v23_described_text_and_rejects_malformed(self):
        self.track.unlink()
        plain = self.work / "plain.mp3"
        checked(ARGS.ffmpeg, "-v", "error", "-f", "lavfi", "-i", "sine=duration=1",
                "-c:a", "libmp3lame", "-id3v2_version", "0", "-map_metadata", "-1", plain)
        audio = plain.read_bytes()
        frames = [
            (b"TXXX", b"\x03desc\x00caf\xc3\xa9"),
            (b"COMM", b"\x03engnote\x00caf\xc3\xa9"),
            (b"USLT", b"\x02eng" + "words".encode("utf-16-be") + b"\x00\x00" +
             "song".encode("utf-16-be")),
            (b"COMM", b"\x03engmissing-separator"),
        ]
        track = self.source / "song.mp3"
        track.write_bytes(id3v23(frames, padding=128) + audio)
        original = track.read_bytes()
        result = self.repair(self.source, "--rules", "mp3.text-encoding")
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        target = self.output / "repaired-metadata" / self.source.name / track.name
        self.assertTrue(target.exists(), result.stdout + result.stderr)
        repaired = target.read_bytes()
        values, end = parse_id3v23(repaired)
        wide = lambda value: b"\xff\xfe" + value.encode("utf-16-le")
        self.assertEqual(values, [
            (b"TXXX", b"\x01" + wide("desc") + b"\x00\x00" + wide("caf\u00e9")),
            (b"COMM", b"\x01eng" + wide("note") + b"\x00\x00" + wide("caf\u00e9")),
            (b"USLT", b"\x01eng" + wide("words") + b"\x00\x00" + wide("song")),
            frames[-1],
        ])
        self.assertEqual(repaired[end:], audio)
        self.assertEqual(track.read_bytes(), original)
        probe = self.probe(target)
        self.assertEqual(probe["streams"][0]["codec_name"], "mp3")
        self.assertEqual(probe["format"]["tags"]["desc"], "caf\u00e9")
        self.assertEqual(probe["format"]["tags"]["comment-note-eng"], "caf\u00e9")
        self.assertEqual(probe["format"]["tags"]["lyrics-words-eng"], "song")
        report = json.loads((target.parent / "repair-report.json").read_text(encoding="utf-8"))
        self.assertEqual({f["status"] for f in report["findings"]}, {"repaired", "manual-review"})
        self.assertTrue(target.exists(), result.stdout + result.stderr)

    def test_repair_preserves_flac_padding_and_audio_position(self):
        toc = "CDTOC=A+96+1234"
        self.track.write_bytes(add_vorbis_comments(self.repair_fixture.read_bytes(), [toc, toc]))
        original = self.track.read_bytes()
        before, source_offset = blocks(original)
        self.assertTrue(any(kind == 1 for kind, _ in before))
        result = self.repair(self.source, "--rules", "flac.duplicate-comments")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        target = self.output / "repaired-metadata" / self.source.name / self.track.name
        repaired = target.read_bytes()
        after, output_offset = blocks(repaired)
        self.assertEqual(output_offset, source_offset)
        self.assertEqual(repaired[output_offset:], original[source_offset:])
        self.assertGreaterEqual(sum(len(data) for kind, data in after if kind == 1),
                                sum(len(data) for kind, data in before if kind == 1))
        self.assertEqual(self.track.read_bytes(), original)

    def test_repair_preserves_invalid_empty_comments_and_distinct_vendor_blocks(self):
        source = self.track
        malformed = b"BAD\x01="
        duplicate = b"CDTOC=A"
        first = vorbis_comment_payload("AFC first", [duplicate, duplicate, malformed])
        second = vorbis_comment_payload("AFC second", [duplicate, duplicate])
        original = replace_vorbis_comment_blocks(self.repair_fixture.read_bytes(), [first, second])
        source.write_bytes(original)
        same_vendor = self.source / "same-vendor.flac"
        same_vendor_blocks = [vorbis_comment_payload("AFC same", [duplicate, duplicate, malformed]),
                              vorbis_comment_payload("AFC same", [duplicate, duplicate, malformed])]
        same_vendor_original = replace_vorbis_comment_blocks(
            self.repair_fixture.read_bytes(), same_vendor_blocks)
        same_vendor.write_bytes(same_vendor_original)

        result = self.repair(self.source, "--rules",
                             "flac.invalid-comments,flac.empty-comments,flac.duplicate-comments,"
                             "flac.multiple-comment-blocks")
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        target = self.output / "repaired-metadata" / self.source.name / source.name
        repaired = target.read_bytes()
        comment_blocks = [payload for kind, payload in blocks(repaired)[0] if kind == 4]
        self.assertEqual(len(comment_blocks), 2)
        self.assertEqual([payload[:4 + int.from_bytes(payload[:4], "little")]
                          for payload in comment_blocks],
                         [first[:4 + int.from_bytes(first[:4], "little")],
                          second[:4 + int.from_bytes(second[:4], "little")]])
        self.assertIn(malformed, comment_blocks[0])
        self.assertEqual(source.read_bytes(), original)
        same_vendor_target = target.parent / same_vendor.name
        same_vendor_repaired = same_vendor_target.read_bytes()
        same_vendor_comments = [payload for kind, payload in blocks(same_vendor_repaired)[0] if kind == 4]
        self.assertEqual(len(same_vendor_comments), 2)
        self.assertTrue(all(malformed in payload for payload in same_vendor_comments))
        self.assertEqual(same_vendor.read_bytes(), same_vendor_original)
        report = json.loads((target.parent / "repair-report.json").read_text(encoding="utf-8"))
        self.assertIn(("flac.invalid-comments", "manual-review"),
                      {(item["rule"], item["status"]) for item in report["findings"]})
        self.assertIn(("flac.multiple-comment-blocks", "manual-review"),
                      {(item["rule"], item["status"]) for item in report["findings"]})

    def test_repair_creates_padding_when_flac_metadata_shrinks(self):
        source = add_vorbis_comments(self.repair_fixture.read_bytes(), ["EMPTYTAG="])
        metadata, audio_offset = blocks(source)
        metadata = [(kind, payload) for kind, payload in metadata if kind != 1]
        original = b"fLaC" + b"".join(
            bytes([kind | (128 if index == len(metadata) - 1 else 0)]) + len(payload).to_bytes(3, "big") + payload
            for index, (kind, payload) in enumerate(metadata)) + source[audio_offset:]
        self.track.write_bytes(original)
        source_offset = blocks(original)[1]
        result = self.repair(self.source, "--rules", "flac.empty-comments")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        target = self.output / "repaired-metadata" / self.source.name / self.track.name
        repaired = target.read_bytes()
        after, output_offset = blocks(repaired)
        self.assertEqual(output_offset, source_offset)
        self.assertEqual(repaired[output_offset:], original[source_offset:])
        self.assertTrue(any(kind == 1 for kind, _ in after))

    def test_repair_dry_run_reports_all_findings_without_output(self):
        toc = "CDTOC=A+96+1234"
        data = add_vorbis_comments(self.repair_fixture.read_bytes(), [toc, toc])
        self.track.unlink()
        for index in range(30):
            (self.source / f"{index:02}.flac").write_bytes(data)
        before = {path.name: path.read_bytes() for path in self.source.iterdir()}
        result = self.repair(self.source, "--dry-run", "--jobs", "3", "--rules", "flac.duplicate-comments")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        report = json.loads(next(line for line in result.stdout.splitlines() if line.startswith('{"schemaVersion"')))
        self.assertEqual(report["status"], "dry-run")
        self.assertEqual(len(report["findings"]), 30)
        self.assertTrue(all(f["status"] == "repairable" for f in report["findings"]))
        self.assertEqual(report["findings"][0]["risk"]["label"], "Compatibility caution")
        self.assertIn("leavingUnchanged", report["findings"][0]["risk"])
        self.assertIn("fixing", report["findings"][0]["risk"])
        self.assertIn("plannedRules", report["files"][0])
        self.assertNotIn("appliedRules", report["files"][0])
        self.assertIn("not been installed", report["files"][0]["impact"]["audio"])
        self.assertIn("Repair inspection: 30/30 files (100%)", result.stdout)
        self.assertLess(result.stdout.index("Repair discovery:"), result.stdout.index("Repair inspection:"))
        self.assertNotIn("Repair installation:", result.stdout)
        self.assertNotIn("\x1b", result.stdout)
        self.assertFalse(self.output.exists())
        self.assertEqual({path.name: path.read_bytes() for path in self.source.iterdir()}, before)
        rejected = self.repair(self.source, "--jobs", "0", "--dry-run")
        self.assertNotEqual(rejected.returncode, 0)

    def test_repair_dry_run_reports_conflicts_and_manual_findings(self):
        self.track.write_bytes(add_vorbis_comments(self.repair_fixture.read_bytes(), ["CDTOC=A", "CDTOC=B"]))
        existing = self.output / "repaired-metadata" / self.source.name
        existing.mkdir(parents=True)
        (existing / ".repair-in-progress").mkdir()
        result = self.repair(self.source, "--dry-run", "--rules", "flac.duplicate-comments")
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        report = json.loads(next(line for line in result.stdout.splitlines() if line.startswith('{"schemaVersion"')))
        self.assertEqual(report["findings"][0]["status"], "manual-review")
        self.assertTrue((existing / ".repair-in-progress").is_dir())
        self.assertFalse((existing / "repair-report.json").exists())

    def test_repair_existing_marker_blocks_run_even_with_overwrite_and_names_marker(self):
        self.track.write_bytes(add_vorbis_comments(self.repair_fixture.read_bytes(), ["CDTOC=A", "CDTOC=A"]))
        before = {path.name: path.read_bytes() for path in self.source.iterdir()}
        existing = self.output / "repaired-metadata" / self.source.name
        marker = existing / ".repair-in-progress"
        marker.mkdir(parents=True)
        result = self.repair(self.source, "--overwrite", "--rules", "flac.duplicate-comments")
        output = result.stdout + result.stderr
        self.assertNotEqual(result.returncode, 0, output)
        self.assertIn("contains in-progress marker", output)
        self.assertIn(".repair-in-progress", output)
        self.assertIn("overwrite does not clear it", output)
        self.assertTrue(marker.is_dir())
        self.assertEqual([path.name for path in existing.iterdir()], [".repair-in-progress"])
        self.assertEqual({path.name: path.read_bytes() for path in self.source.iterdir()}, before)

    def test_repair_parallel_workers_match_serial_output(self):
        toc = "CDTOC=A+96+1234"
        data = add_vorbis_comments(self.repair_fixture.read_bytes(), [toc, toc])
        self.track.write_bytes(data)
        for index in range(7):
            (self.source / f"track-{index}.flac").write_bytes(data)
        for jobs in ("1", "4"):
            result = self.repair(self.source, "--jobs", jobs, "--rules", "flac.duplicate-comments",
                                 output=self.work / ("output-" + jobs))
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        one = self.work / "output-1" / "repaired-metadata" / self.source.name
        four = self.work / "output-4" / "repaired-metadata" / self.source.name
        for source in self.source.iterdir():
            self.assertEqual((one / source.name).read_bytes(), (four / source.name).read_bytes())
            self.assertEqual(source.read_bytes(), data)

    @unittest.skipUnless(os.name == "nt", "Windows deny-delete replacement failure")
    def test_parallel_repair_stops_on_install_failure_and_cleans_staged_files(self):
        toc = "CDTOC=A+96+1234"
        data = add_vorbis_comments(self.repair_fixture.read_bytes(), [toc, toc])
        self.track.unlink()
        for name in ("a.flac", "b.flac"):
            (self.source / name).write_bytes(data)
        target = self.output / "repaired-metadata" / self.source.name
        target.mkdir(parents=True)
        (target / "a.flac").write_bytes(b"existing destination")
        with deny_delete(target / "a.flac"):
            result = self.repair(self.source, "--overwrite", "--jobs", "4", "--rules", "flac.duplicate-comments")
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual((target / "a.flac").read_bytes(), b"existing destination")
        self.assertFalse((target / "b.flac").exists())
        self.assertFalse(list(target.glob(".afc-repair-*.tmp")))
        self.assertTrue((target / ".repair-in-progress").exists())
        summary = (target / "repair-summary.html").read_text(encoding="utf-8")
        self.assertIn("Run status: failed", summary)
        self.assertIn("a.flac</strong><br>Not fixed (repair failed): Remove exact duplicate", summary)
        self.assertIn("b.flac</strong><br>Not fixed (not attempted):", summary)
        self.assertNotIn("Fixed and verified", summary)
        report = json.loads((target / "repair-report.json").read_text(encoding="utf-8"))
        failed_file = next(file for file in report["files"] if file["source"] == "a.flac")
        self.assertEqual(failed_file["status"], "failed")
        self.assertIn("plannedRules", failed_file)
        self.assertNotIn("appliedRules", failed_file)
        self.assertIn("not verified and installed", failed_file["impact"]["audio"])
        self.assertEqual((self.source / "a.flac").read_bytes(), data)
        self.assertEqual((self.source / "b.flac").read_bytes(), data)
        self.assertRegex(result.stdout, r"Repair installation: 0/2 verified files installed \(0%\).*\[stopped\]")
        self.assertNotIn("2/2 verified files installed (100%)", result.stdout)

    @unittest.skipUnless(os.name == "nt", "Windows deny-delete replacement failure")
    def test_repair_album_view_orders_by_severity_before_repair_status(self):
        toc = "CDTOC=A+96+1234"
        self.track.unlink()
        (self.source / "a.flac").write_bytes(add_vorbis_comments(self.repair_fixture.read_bytes(), [toc, toc]))
        review = self.source / "Review"
        review.mkdir()
        (review / "conflict.flac").write_bytes(add_vorbis_comments(
            self.repair_fixture.read_bytes(), ["CDTOC=A+96+1234", "CDTOC=B+96+5678"]))
        target = self.output / "repaired-metadata" / self.source.name
        target.mkdir(parents=True)
        (target / "a.flac").write_bytes(b"existing destination")
        with deny_delete(target / "a.flac"):
            result = self.repair(self.source, "--overwrite", "--rules", "flac.duplicate-comments")
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        summary = (target / "repair-summary.html").read_text(encoding="utf-8")
        self.assertIn("a.flac</strong><br>Not fixed (repair failed):", summary)
        albums = summary[summary.index("<h2>Albums by severity</h2>"):]
        # A failed low-risk album must not precede an album needing manual review.
        self.assertLess(albums.index("conflict.flac"), albums.index("a.flac"))

    def test_repair_rejects_existing_output_unless_overwrite_is_enabled(self):
        toc = "CDTOC=A+96+1234"
        self.track.write_bytes(add_vorbis_comments(
            self.repair_fixture.read_bytes(), [toc, toc]))
        source_before = self.track.read_bytes()
        target = self.output / "repaired-metadata" / self.source.name / self.track.name
        target.parent.mkdir(parents=True)
        target.write_bytes(b"existing destination")

        rejected = self.repair()
        self.assertNotEqual(rejected.returncode, 0, rejected.stdout + rejected.stderr)
        self.assertEqual(target.read_bytes(), b"existing destination")
        self.assertEqual(self.track.read_bytes(), source_before)

        replaced = self.repair(self.source, "--overwrite")
        self.assertEqual(replaced.returncode, 0, replaced.stdout + replaced.stderr)
        tags = [tag for kind, payload in blocks(target.read_bytes())[0] if kind == 4
                for tag in parse_vorbis_comments(payload)]
        self.assertEqual(sum(tag.lower().startswith("cdtoc=") for tag in tags), 1)
        self.assertEqual(self.track.read_bytes(), source_before)

    def test_repair_conflict_paths_are_logged_without_console_lists(self):
        contents = add_vorbis_comments(self.repair_fixture.read_bytes(), ["CDTOC=A", "CDTOC=A"])
        self.track.write_bytes(self.repair_fixture.read_bytes())
        preview_directory = self.work / "repair-previews"
        preview_directory.mkdir()
        env = os.environ.copy()
        for name in ("TMPDIR", "TMP", "TEMP"):
            env[name] = str(preview_directory)
        names = [f"album-{index}" for index in range(32)]
        for name in names:
            album = self.source / name
            album.mkdir()
            (album / "track \u97f3.flac").write_bytes(contents)
        source_before = {path.relative_to(self.source): path.read_bytes()
                         for path in self.source.rglob("*") if path.is_file()}
        for mode in ("menu", "cli"):
            with self.subTest(mode=mode):
                output = self.output / "repaired-metadata" / ("Library" if mode == "menu" else self.source.name)
                targets = [output / name / "track \u97f3.flac" for name in names]
                for target in targets:
                    target.parent.mkdir(parents=True)
                    target.write_bytes(b"previous repair result")
                if mode == "menu":
                    result = self.legacy(
                        [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}],
                        "4\n2\n\n\nRUN\n", env=env, LogLevel=2)
                else:
                    result = self.repair(self.source, "--log-level", "info")
                self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertIn("64 existing destination conflict(s)", result.stdout)
                self.assertNotIn("    COLLISION:", result.stdout)
                self.assertNotIn("    Existing:", result.stdout)
                self.assertIn("Full conflict paths are in the session log:", result.stdout)
                log = self.session_log(result)
                for target in targets:
                    self.assertNotIn(str(target), result.stdout)
                    self.assertIn(str(target), log)
                    self.assertEqual(target.read_bytes(), b"previous repair result")
                self.assertFalse((output / "repair-report.json").exists())
        self.assertEqual({path.relative_to(self.source): path.read_bytes()
                          for path in self.source.rglob("*") if path.is_file()}, source_before)

    def test_manual_repair_uses_confirmation_and_copies_affected_folder(self):
        self.track.write_bytes(self.repair_fixture.read_bytes())
        album = self.source / "album & \u97f3"
        album.mkdir()
        track = album / "track.flac"
        track.write_bytes(add_vorbis_comments(self.repair_fixture.read_bytes(),
                                              ["CDTOC=A+96+1234", "CDTOC=A+96+1234"]))
        note = album / "notes.txt"
        note.write_bytes(b"keep unchanged")
        cover = album / "cover.png"
        cover.write_bytes(self.image)
        cue = album / "album.cue"
        cue.write_bytes(b"FILE source.flac WAVE")
        before = {path.relative_to(self.source): path.read_bytes()
                  for path in self.source.rglob("*") if path.is_file()}
        libraries = [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}]
        inspected = self.legacy(libraries, "4\n\n")
        self.assertEqual(inspected.returncode, 0, inspected.stdout + inspected.stderr)
        self.assertIn("Inspect FLAC/MP3 (no repaired copies)", inspected.stdout)
        self.assertIn("flac.duplicate-comments", inspected.stdout)
        self.assertFalse((self.output / "repaired-metadata").exists())
        self.assertEqual({path.relative_to(self.source): path.read_bytes()
                          for path in self.source.rglob("*") if path.is_file()}, before)
        result = self.legacy(libraries, "4\n2\n\n\nRUN\n")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        output = self.output / "repaired-metadata" / "Library" / album.name
        self.assertEqual((output / "notes.txt").read_bytes(), b"keep unchanged")
        self.assertEqual((output / cover.name).read_bytes(), cover.read_bytes())
        self.assertEqual((output / cue.name).read_bytes(), cue.read_bytes())
        self.assertTrue((output / "track.flac").is_file())
        self.assertEqual({path.relative_to(self.source): path.read_bytes()
                          for path in self.source.rglob("*") if path.is_file()}, before)
        self.assertIn("Output location: " + str(self.output / "repaired-metadata" / "Library"), result.stdout)
        self.assertTrue((output.parent / "repair-report.json").is_file())
        summary = (output.parent / "repair-summary.html").read_text(encoding="utf-8")
        self.assertIn("Repair summary:", result.stdout)
        self.assertIn("flac.duplicate-comments: 1 repairable finding(s)", result.stdout)
        self.assertLess(result.stdout.index("Repair preview:"), result.stdout.index("Repair installation:"))
        self.assertIn("<strong>album &amp; \u97f3</strong>", summary)
        self.assertIn("track.flac</strong><br>Fixed and verified: Removed exact duplicate", summary)
        self.assertIn('<span class="sev medium">Medium</span> <strong>FLAC: duplicate tag values</strong>', summary)
        self.assertIn("Issues by severity", summary)
        self.assertIn("flac.duplicate-comments", summary)
        self.assertIn("<strong>If left unchanged:</strong>", summary)
        self.assertIn("<strong>If fixed:</strong>", summary)
        self.assertIn("1 repaired, 3 copied unchanged", summary)
        self.assertFalse(list(self.output.rglob(".afc-convert-*")))
        self.assertFalse((output.parent / self.track.name).exists())
        self.assertLess(result.stdout.index("Repair discovery:"),
                        result.stdout.index("Operation preview: validate and repair"))
        self.assertIn("Repair inspection: 2/2 files (100%)", result.stdout)
        self.assertIn("Repair planning:", result.stdout)
        self.assertIn("Repair installation: 4/4 verified files installed (100%)", result.stdout)
        self.assertNotIn("\x1b", result.stdout)

    def test_manual_repair_can_opt_in_to_flac_recovery(self):
        data = bytearray(self.plain)
        self.assertEqual(data[:4], b"fLaC")
        # Advertise an incompatible channel count without changing frames or their PCM witness.
        data[20] ^= 0x02
        self.track.write_bytes(data)
        libraries = [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}]
        result = self.legacy(libraries, "4\n2\nRECOVERY\n\n\nRUN\n")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        target = self.output / "repaired-metadata" / "Library"
        report = json.loads((target / "repair-report.json").read_bytes())
        self.assertTrue(report["recoverFlac"])
        self.assertEqual(report["repairedFiles"], 1)
        self.assertEqual((target / self.track.name).read_bytes(), self.plain)
        self.assertEqual(self.track.read_bytes(), data)

    def test_manual_repair_preparation_progress_before_cancellation(self):
        self.track.write_bytes(add_vorbis_comments(
            self.repair_fixture.read_bytes(), ["CDTOC=A", "CDTOC=A"]))
        before = self.track.read_bytes()
        libraries = [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}]
        result = self.legacy(libraries, "4\n2\n\n\n\n")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("Repair inspection: 1/1 files (100%)", result.stdout)
        self.assertNotIn("Repair installation:", result.stdout)
        self.assertFalse(self.output.exists())
        self.assertEqual(self.track.read_bytes(), before)

    def test_manual_repair_preview_includes_all_findings_without_writing_repair_output(self):
        contents = add_vorbis_comments(self.repair_fixture.read_bytes(), ["CDTOC=A", "CDTOC=A"])
        self.track.unlink()
        for index in range(27):
            (self.source / f"track-{index:02}.flac").write_bytes(contents)
        temp = self.work / "preview-temp"
        temp.mkdir()
        libraries = [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}]
        result = self.legacy(libraries, "4\n2\n\n\n\n",
                             env=dict(os.environ, TEMP=str(temp), TMP=str(temp), TMPDIR=str(temp)))
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("flac.duplicate-comments: 27 repairable finding(s)", result.stdout)
        self.assertNotIn("track-00.flac", result.stdout)
        self.assertNotIn("Repair installation:", result.stdout)
        report, = temp.rglob("*.html")
        preview = report.read_text(encoding="utf-8")
        self.assertIn("No repairs have run", preview)
        self.assertIn("Issues by severity", preview)
        self.assertEqual(preview.count('data-search-group="issue"'), 1)
        self.assertIn("<strong>If left unchanged:</strong>", preview)
        self.assertIn("<strong>If fixed:</strong>", preview)
        # Each planned fix appears once in the issue view and once in the album view.
        self.assertEqual(preview.count("Planned fix: Remove exact duplicate"), 54)
        self.assertIn("all 27 track(s)", preview)
        self.assertIn("track-26.flac</strong><br>Planned fix:", preview)
        self.assertIn("retaining the first occurrence: CDTOC", preview)
        self.assertNotIn("Fixed and verified", preview)
        self.assertFalse(self.output.exists())
        self.assertEqual(len(list(self.source.iterdir())), 27)
        self.assertTrue(all(path.read_bytes() == contents for path in self.source.iterdir()))

        result = self.legacy(libraries, "4\n2\n\n\nRUN\n",
                             env=dict(os.environ, TEMP=str(self.source), TMP=str(self.source),
                                      TMPDIR=str(self.source)))
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse(self.output.exists())
        self.assertEqual(len(list(self.source.iterdir())), 27)

    def test_repair_summary_groups_issues_by_severity_album_and_track(self):
        self.track.write_bytes(self.repair_fixture.read_bytes())
        album = self.source / "Album"
        album.mkdir()
        (album / "t1.flac").write_bytes(add_vorbis_comments(
            self.repair_fixture.read_bytes(), ["CDTOC=A", "CDTOC=A", "COMMENT="]))
        (album / "t2.flac").write_bytes(add_vorbis_comments(
            self.repair_fixture.read_bytes(), ["CDTOC=A", "CDTOC=A"]))
        (album / "t3.flac").write_bytes(self.repair_fixture.read_bytes())
        result = self.repair()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        summary = (self.output / "repaired-metadata" / self.source.name / "repair-summary.html").read_text(encoding="utf-8")
        issues = summary[summary.index("<h2>Issues by severity</h2>"):summary.index("<h2>Albums by severity</h2>")]
        albums = summary[summary.index("<h2>Albums by severity</h2>"):]
        self.assertLess(issues.index("FLAC: duplicate tag values"), issues.index("FLAC: empty tags"))
        self.assertIn("Album</a> - 2 of 3 tracks", issues)
        self.assertIn("Album</a> - 1 of 3 tracks", issues)
        self.assertEqual(issues.count("This track also has:"), 2)
        self.assertEqual(albums.count('data-search-group="album"'), 1)
        self.assertNotIn(self.track.name, albums)
        self.assertIn("2 of 3 tracks affected; 2 issue(s); 1 track(s) with multiple issues", albums)
        self.assertIn("t1.flac</strong> <small>(2 issues)</small>", albums)
        self.assertIn("1 track(s) have more than one issue", summary)

    def test_manual_repair_can_opt_in_to_redundant_id3v1_removal(self):
        self.track.unlink()
        plain = self.work / "plain.mp3"
        checked(ARGS.ffmpeg, "-v", "error", "-f", "lavfi", "-i", "sine=duration=1",
                "-c:a", "libmp3lame", "-id3v2_version", "0", "-map_metadata", "-1", plain)
        audio = plain.read_bytes()
        track = self.source / "song.mp3"
        original = id3v23([(b"TIT2", b"\x00Song")]) + audio + id3v1(b"Song")
        track.write_bytes(original)
        libraries = [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}]
        result = self.legacy(libraries, "4\n2\n\nYES\nRUN\n")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        target = self.output / "repaired-metadata" / "Library" / track.name
        _, end = parse_id3v23(target.read_bytes())
        self.assertEqual(target.read_bytes()[end:], audio)
        self.assertEqual(track.read_bytes(), original)
        summary = (target.parent / "repair-summary.html").read_text(encoding="utf-8")
        self.assertIn("song.mp3</strong><br>Fixed and verified: Removed ID3v1 tag", summary)
        self.assertIn("Older players that read only ID3v1 may stop showing its fields.", summary)

    def test_repair_summary_destination_conflict_preserves_existing_file(self):
        self.track.write_bytes(add_vorbis_comments(
            self.repair_fixture.read_bytes(), ["CDTOC=A", "CDTOC=A"]))
        target = self.output / "repaired-metadata" / self.source.name
        target.mkdir(parents=True)
        summary = target / "repair-summary.html"
        summary.write_text("existing summary", encoding="utf-8")
        self.assertNotEqual(self.repair().returncode, 0)
        self.assertEqual(summary.read_text(encoding="utf-8"), "existing summary")
        self.assertFalse((target / self.track.name).exists())
        (self.source / summary.name).write_text("source companion", encoding="utf-8")
        result = self.repair(self.source, "--overwrite")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("reserved report", result.stdout + result.stderr)
        self.assertEqual(summary.read_text(encoding="utf-8"), "existing summary")
        self.assertEqual((self.source / summary.name).read_text(encoding="utf-8"), "source companion")

    @unittest.skipUnless(os.name == "nt", "Windows junction output-redirection guard")
    def test_repair_rejects_junction_in_nested_output_path(self):
        album = self.source / "album"
        album.mkdir()
        track = album / "track.flac"
        track.write_bytes(add_vorbis_comments(self.repair_fixture.read_bytes(), ["CDTOC=A", "CDTOC=A"]))
        redirected = self.work / "redirected-output"
        redirected.mkdir()
        sentinel = redirected / "sentinel.txt"
        sentinel.write_text("untouched", encoding="utf-8")
        output_album = self.output / "repaired-metadata" / self.source.name / "album"
        output_album.parent.mkdir(parents=True)
        result = run(os.environ["ComSpec"], "/c", "mklink", "/J", str(output_album), str(redirected))
        if result.returncode:
            self.skipTest("Could not create a directory junction: " + result.stderr)

        repair = self.repair(self.source, "--rules", "flac.duplicate-comments")
        self.assertNotEqual(repair.returncode, 0, repair.stdout + repair.stderr)
        self.assertIn("redirected or unverifiable directory component", repair.stdout + repair.stderr)
        self.assertEqual(sentinel.read_text(encoding="utf-8"), "untouched")
        self.assertFalse((redirected / "track.flac").exists())
        self.assertEqual(track.read_bytes(),
                         add_vorbis_comments(self.repair_fixture.read_bytes(), ["CDTOC=A", "CDTOC=A"]))

    def test_repair_rejects_source_file_links_before_creating_output(self):
        linked_file = self.source / "linked.flac"
        try:
            linked_file.symlink_to(self.repair_fixture)
        except (OSError, NotImplementedError) as error:
            self.skipTest("Could not create a file symlink: " + str(error))

        result = self.repair()
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("link or reparse point", result.stdout + result.stderr)
        self.assertIn(str(linked_file), result.stdout + result.stderr)
        self.assertFalse(self.output.exists())

    def test_repair_root_and_subfolder_are_copied_once(self):
        album = self.source / "album"
        album.mkdir()
        (album / "notes.txt").write_bytes(b"keep")
        (album / "track.flac").write_bytes(add_vorbis_comments(self.repair_fixture.read_bytes(),
                                                               ["CDTOC=A+96+1234", "CDTOC=A+96+1234"]))
        sources = {p: p.read_bytes() for p in self.source.rglob("*") if p.is_file()}
        result = self.repair()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        output = self.output / "repaired-metadata" / self.source.name
        self.assertTrue((output / self.track.name).is_file())
        self.assertTrue((output / "album" / "track.flac").is_file())
        self.assertEqual((output / "album" / "notes.txt").read_bytes(), b"keep")
        report = json.loads((output / "repair-report.json").read_text(encoding="utf-8"))
        self.assertEqual(report["repairedFiles"], 2)
        self.assertTrue((output / "repair-summary.html").is_file())
        self.assertFalse((output / ".repair-in-progress").exists())
        self.assertEqual({p: p.read_bytes() for p in self.source.rglob("*") if p.is_file()}, sources)

    def test_flac_reports_current_album_folder_during_conversion(self):
        first = self.source / "Artist A" / "Album \u97f3"
        disc = first / "CD 1"
        second = self.source / "Artist B" / "Album \u97f3"
        for folder in (disc, second):
            folder.mkdir(parents=True)
        for track in (first / "one.flac", first / "two.flac", disc / "three.flac",
                      second / "four.flac"):
            track.write_bytes(self.fixture.read_bytes())
        before = {p.relative_to(self.source): hashlib.sha256(p.read_bytes()).digest()
                  for p in self.source.rglob("*") if p.is_file()}

        result = self.legacy(
            [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}],
            MENU_CONVERT_FLAC + "RUN\n", LogLevel=1)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assert_summary(result, "Completed", 5, "audio files")
        self.assertNotIn("Processing:", result.stdout)

        prefix = "Processing album folder: "
        console_folders = [line.split(prefix, 1)[1] for line in result.stdout.splitlines()
                           if prefix in line]
        self.assertEqual(set(console_folders), {str(self.source), str(first), str(disc), str(second)})
        log_line = next(line for line in result.stdout.splitlines() if "Session log: " in line)
        log_path = Path(log_line.split("Session log: ", 1)[1])
        current_folder = None
        log_folders = []
        installed = 0
        for line in log_path.read_text(encoding="utf-8").splitlines():
            if prefix in line:
                folder = line.split(prefix, 1)[1]
                self.assertNotEqual(folder, current_folder)
                current_folder = folder
                log_folders.append(folder)
            elif "Installed '" in line and " preservation checks," in line:
                relative_target = line.split("Installed '", 1)[1].split("': ", 1)[0]
                self.assertEqual(current_folder, str(self.source / Path(relative_target).parent))
                installed += 1
        self.assertEqual(console_folders, log_folders)
        self.assertEqual(installed, 5)
        self.assertEqual({p.relative_to(self.source): hashlib.sha256(p.read_bytes()).digest()
                          for p in self.source.rglob("*") if p.is_file()}, before)

    def test_flac_reports_album_before_conversion_failure(self):
        self.track.write_bytes(b"invalid audio")
        self.original_hash = hashlib.sha256(self.track.read_bytes()).digest()
        result = self.legacy(
            [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}],
            MENU_CONVERT_FLAC + "RUN\n", LogLevel=6)
        self.assertNotEqual(result.returncode, 0)
        album_message = f"Processing album folder: {self.source}"
        self.assertIn(album_message, result.stdout)
        self.assertLess(result.stdout.index(album_message), result.stdout.index("Conversion failed ("))
        self.assertNotIn("Audio conversion finished;", result.stdout)
        self.assertEqual(hashlib.sha256(self.track.read_bytes()).digest(), self.original_hash)

    def test_flac_skips_unchanged_audio_folders_and_keeps_written_folders_complete(self):
        artist = self.source / "Artist \u97f3"
        album = artist / "AlbumA"
        artwork = album / "Artwork"
        empty = album / "Empty"
        unchanged = artist / "AlbumB"
        nested = unchanged / "nested"
        scans = artist / "Scans"
        for directory in (artwork, empty, nested, scans):
            directory.mkdir(parents=True)
        (album / "second.FLAC").write_bytes(self.fixture.read_bytes())
        (album / "bonus.MP3").write_bytes(b"copied beside a conversion")
        (artwork / "cover.png").write_bytes(self.image)
        (scans / "scan.png").write_bytes(self.image)
        (self.source / "README").write_bytes(b"extensionless companion")
        extensions = ("MP3", "aac", "ogg", "oga", "opus", "wma", "aif", "aiff",
                      "alac", "mp4", "mka", "ac3", "m4b", "m4p", "mp2", "mp1",
                      "au", "snd", "aifc", "caf", "tak", "tta", "shn", "amr")
        for extension in extensions:
            (nested / ("track." + extension)).write_bytes(("unchanged " + extension).encode())
        (unchanged / "cover.png").write_bytes(self.image)
        (unchanged / "notes").write_bytes(b"skipped with its album")
        before = {p.relative_to(self.source): p.read_bytes()
                  for p in self.source.rglob("*") if p.is_file()}
        result = self.legacy(
            [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}],
            MENU_CONVERT_FLAC + "RUN\n")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assert_summary(result, "Completed", 2, "audio files", copied=4)
        self.assertNotIn("Skipped: " + str(unchanged.relative_to(self.source)), result.stdout)
        self.assertEqual({p.relative_to(self.source): p.read_bytes()
                          for p in self.source.rglob("*") if p.is_file()}, before)
        destination = self.output / "normalized-flac" / "Library"
        skipped = unchanged.relative_to(self.source)
        kept = {relative: content for relative, content in before.items()
                if skipped not in relative.parents}
        for relative, content in kept.items():
            if relative.suffix.lower() != ".flac":
                self.assertEqual((destination / relative).read_bytes(), content)
        self.assertEqual(
            {p.relative_to(destination) for p in destination.rglob("*") if p.is_dir()},
            {p.relative_to(self.source) for p in self.source.rglob("*")
             if p.is_dir() and p != unchanged and unchanged not in p.parents})
        expected_files = {p.with_suffix(".flac") if p.suffix.lower() == ".flac" else p for p in kept}
        expected_files.update(Path(str(p.with_suffix(".flac")) + ".flac-metadata")
                              for p in kept if p.suffix.lower() == ".flac")
        expected_files.add(Path("conversion-audit.json"))
        self.assertEqual({p.relative_to(destination) for p in destination.rglob("*") if p.is_file()},
                         expected_files)
        report = self.audit(destination)
        self.assertEqual(report["skippedAudio"], [])
        self.assertEqual(report["counts"]["installedCompanions"], 4)
        self.assertEqual(report["counts"]["skippedUnchangedDirectories"], 1)
        self.assertEqual([(Path(item["source"]), item["files"], item["audioFiles"])
                          for item in report["skippedUnchangedDirectories"]],
                         [(skipped, len(extensions) + 2, len(extensions))])

    def test_flac_library_without_conversions_writes_only_report(self):
        for name in ("copy-only", "empty"):
            with self.subTest(name=name):
                source = self.work / name
                source.mkdir()
                (source / "empty child").mkdir()
                if name == "copy-only":
                    (source / "song.mp3").write_bytes(b"unchanged audio")
                    (source / "README").write_bytes(b"unchanged document")
                before = {p.relative_to(source): p.read_bytes()
                          for p in source.rglob("*") if p.is_file()}
                result = self.legacy(
                    [{"isActive": True, "mediaPath": str(source), "mediaName": name}],
                    MENU_CONVERT_FLAC + "RUN\n",
                    FLACSettings={"ffmpeg_exe_name": str(self.work / "must-not-run.exe")})
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assert_summary(result, "Completed", 0, "audio files")
                self.assertNotIn("Processing album folder:", result.stdout)
                destination = self.output / "normalized-flac" / name
                self.assertEqual([p.name for p in destination.iterdir()], ["conversion-audit.json"])
                report = self.audit(destination)
                self.assertEqual(report["status"], "completed")
                self.assertEqual(report["counts"]["plannedAudio"], 0)
                self.assertEqual(report["counts"]["plannedCompanions"], 0)
                self.assertEqual(report["skippedUnchangedDirectories"], [
                    {"source": ".", "files": len(before), "audioFiles": 1 if before else 0}])
                self.assertEqual({p.relative_to(source): p.read_bytes()
                                  for p in source.rglob("*") if p.is_file()}, before)

    def test_flac_directory_collision_fails_before_writing(self):
        (self.source / "collision.wav").write_bytes(b"not decoded during preflight")
        (self.source / "collision.flac").mkdir()
        self.convert(target="flac", success=False)
        self.assertFalse(self.output.exists())

    def test_flac_overwrite_writes_formerly_skipped_folder_completely(self):
        album = self.source / "album"
        album.mkdir()
        (album / "song.mp3").write_bytes(b"unchanged audio")
        (album / "cover.png").write_bytes(self.image)
        result = self.convert(target="flac")
        self.assertIn(f"Processing album folder: {self.source}", result.stdout)
        self.assertNotIn(f"Processing album folder: {album}", result.stdout)
        written = self.destination("flac") / "album"
        self.assertFalse(written.exists())
        self.assertEqual([item["source"] for item in
                          self.audit(self.destination("flac"))["skippedUnchangedDirectories"]], ["album"])
        (album / "new.flac").write_bytes(self.fixture.read_bytes())
        result = self.convert("--overwrite", target="flac")
        self.assertIn(f"Processing album folder: {album}", result.stdout)
        self.assertEqual({p.name for p in written.iterdir()},
                         {"song.mp3", "cover.png", "new.flac", "new.flac.flac-metadata"})
        self.assertEqual(self.audit(self.destination("flac"))["skippedUnchangedDirectories"], [])

    def test_flac_rejects_directory_links_instead_of_omitting_their_contents(self):
        linked_source = self.work / "linked target"
        linked_source.mkdir()
        (linked_source / "keep.txt").write_bytes(b"must not disappear silently")
        link = self.source / "directory link"
        if os.name == "nt":
            result = run(os.environ["ComSpec"], "/c", "mklink", "/J", link, linked_source)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        else:
            link.symlink_to(linked_source, target_is_directory=True)
        self.convert(target="flac", success=False)
        self.assertFalse(self.output.exists())
        self.assertEqual((linked_source / "keep.txt").read_bytes(), b"must not disappear silently")

    def test_mp3_conversion_rejects_source_file_links_before_creating_output(self):
        linked_file = self.source / "linked.flac"
        try:
            linked_file.symlink_to(self.fixture)
        except (OSError, NotImplementedError) as error:
            self.skipTest("Could not create a file symlink: " + str(error))

        result = self.convert(success=False, target="mp3")
        self.assertIn("link or reparse point", result.stdout + result.stderr)
        self.assertIn(str(linked_file), result.stdout + result.stderr)
        self.assertFalse(self.output.exists())

    @unittest.skipUnless(os.name == "nt", "Windows sharing failure during copied audio")
    def test_flac_unsupported_audio_copy_failure_marks_output_failed(self):
        track = self.source / "bonus.mp3"
        track.write_bytes(b"original unconverted audio")
        with deny_delete(track, share=0):
            self.convert(target="flac", success=False)
        failed = next((self.output / "normalized-flac").glob("ERROR_COPY_*"))
        report = self.audit(failed)
        self.assertEqual(report["errorType"], "COPY")
        self.assertEqual(report["counts"]["installedAudio"], 1)
        self.assertEqual(report["counts"]["installedCompanions"], 0)
        self.assertTrue((failed / ".conversion-in-progress").is_dir())
        self.assertEqual(track.read_bytes(), b"original unconverted audio")

    def test_flac_existing_destinations_and_cross_library_preflight(self):
        libraries = [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}]
        target = self.output / "normalized-flac" / "Library" / self.track.name
        target.parent.mkdir(parents=True)
        sidecar = Path(str(target) + ".flac-metadata")
        sidecar.write_bytes(b"existing metadata")
        result = self.legacy(libraries, MENU_CONVERT_FLAC + "RUN\n")
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse(target.exists())
        self.assertEqual(sidecar.read_bytes(), b"existing metadata")
        sidecar.unlink()
        second = self.work / "second"
        second.mkdir()
        (second / "two.flac").write_bytes(self.fixture.read_bytes())
        blocked = self.output / "normalized-flac" / "Second" / "two.flac"
        blocked.parent.mkdir(parents=True)
        blocked.write_bytes(b"existing output")
        libraries.append({"isActive": True, "mediaPath": str(second), "mediaName": "Second"})
        result = self.legacy(libraries, MENU_CONVERT_FLAC + "RUN\n")
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse(target.exists())
        self.assertEqual(blocked.read_bytes(), b"existing output")
        self.assertEqual(hashlib.sha256(self.track.read_bytes()).digest(), self.original_hash)

    def test_conversion_conflicts_have_bounded_console_summary_and_complete_log(self):
        names = [f"previous-result-{index}-\u97f3.pdf" for index in range(64)]
        for name in names:
            (self.source / name).write_bytes(b"source companion")
        source_before = {path.relative_to(self.source): path.read_bytes()
                         for path in self.source.rglob("*") if path.is_file()}
        libraries = [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}]
        for mode, category, selection in (
                ("menu-flac", "normalized-flac", MENU_CONVERT_FLAC + "RUN\n"),
                ("menu-mp3", "converted-mp3", MENU_CONVERT_MP3 + "RUN\n"),
                ("cli-flac", "normalized-flac", None)):
            with self.subTest(mode=mode):
                output = self.output / category / ("Library" if selection else self.source.name)
                output.mkdir(parents=True)
                targets = [output / name for name in names]
                for target in targets:
                    target.write_bytes(b"previous output")
                result = (self.legacy(libraries, selection, LogLevel=2) if selection else
                          self.convert("--log-level", "info", target="flac", success=False))
                self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertIn("already contains 64 planned destination(s)", result.stdout)
                self.assertIn("possibly from a previous run", result.stdout)
                self.assertIn("Choose a different OutDirectory/--output-dir", result.stdout)
                self.assertIn("No conversion was started", result.stdout)
                self.assertIn("Full conflict paths are in the session log:", result.stdout)
                self.assertNotIn("    Existing:", result.stdout)
                self.assertNotIn("Conversion started:", result.stdout)
                self.assertNotIn("Type RUN to run", result.stdout)
                log = self.session_log(result)
                for target in targets:
                    self.assertNotIn(target.name, result.stdout)
                    self.assertIn(str(target), log)
                    self.assertEqual(target.read_bytes(), b"previous output")
                self.assertFalse((output / "conversion-audit.json").exists())
                self.assertFalse((output / ".conversion-in-progress").exists())
                self.assertEqual(set(output.iterdir()), set(targets))
        self.assertEqual({path.relative_to(self.source): path.read_bytes()
                          for path in self.source.rglob("*") if path.is_file()}, source_before)

    def test_conversion_conflict_summary_reports_disabled_detail_logging(self):
        output = self.output / "normalized-flac" / "Library"
        output.mkdir(parents=True)
        target = output / self.track.name
        target.write_bytes(b"previous output")
        result = self.legacy(
            [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}],
            MENU_CONVERT_FLAC + "RUN\n", LogLevel=6)
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("Detailed conflict paths are unavailable", result.stdout)
        self.assertNotIn("Full conflict paths are in the session log:", result.stdout)
        self.assertNotIn(str(target), result.stdout)
        self.assertNotIn(str(target), self.session_log(result))
        self.assertEqual(target.read_bytes(), b"previous output")
        self.assertEqual(hashlib.sha256(self.track.read_bytes()).digest(), self.original_hash)

    def test_conversion_preview_logs_skipped_folder_details_without_console_list(self):
        names = [f"skipped-{index}" for index in range(40)]
        for name in names:
            folder = self.source / name
            folder.mkdir()
            (folder / "unchanged.mp3").write_bytes(b"not converted")
        result = self.legacy(
            [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}],
            MENU_CONVERT_FLAC + "\n", LogLevel=1)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("unchanged folders skipped (audio, no conversions): 40", result.stdout)
        self.assertNotIn("    Skipped:", result.stdout)
        log = self.session_log(result)
        for name in names:
            self.assertNotIn(name, result.stdout)
            self.assertIn(f"Skipped unchanged folder: '{name}'", log)
        self.assertFalse(self.output.exists())

    def test_flac_rejects_output_overlap_names_and_companion_sidecar_collision(self):
        for name in ("..", "Same"):
            libraries = [{"isActive": True, "mediaPath": str(self.source), "mediaName": name}]
            if name == "Same":
                libraries += libraries
            result = self.legacy(libraries, MENU_CONVERT_FLAC + "RUN\n")
            self.assertNotEqual(result.returncode, 0)
            self.assertFalse(self.output.exists())
        library = [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}]
        result = self.legacy(library, MENU_CONVERT_FLAC + "RUN\n", OutDirectory=str(self.source))
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse((self.source / "normalized-flac").exists())
        (self.source / (self.track.name + ".flac-metadata")).write_bytes(b"collision")
        result = self.legacy(library, MENU_CONVERT_FLAC + "RUN\n")
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse(self.output.exists())

    def test_explicit_flac_preserves_metadata_and_companions(self):
        (self.source / "cover.png").write_bytes(self.image)
        self.convert(target="flac")
        target = self.destination("flac") / self.track.name
        self.assertEqual(Path(str(target) + ".flac-metadata").read_bytes(), self.prefix)
        self.assertEqual((self.destination("flac") / "cover.png").read_bytes(), self.image)
        self.assertEqual(len([s for s in self.probe(target)["streams"]
                             if s.get("disposition", {}).get("attached_pic")]), 2)
        self.convert("--overwrite", target="flac")
        self.assertEqual(Path(str(target) + ".flac-metadata").read_bytes(), self.prefix)

    def sidecar_config(self, **sidecars):
        settings = json.loads(self.config.read_text(encoding="utf-8"))
        settings["MetadataSidecars"].update(sidecars)
        path = self.work / "sidecar-config.json"
        path.write_text(json.dumps(settings), encoding="utf-8")
        return path

    def test_json_sidecar_holds_readable_metadata_and_exact_archive(self):
        config = self.sidecar_config(Format="json")
        for target, audio in (("mp3", self.mp3()), ("flac", self.destination("flac") / self.track.name)):
            self.convert(config=config, target=target)
            self.assertFalse(Path(str(audio) + ".flac-metadata").exists())
            sidecar = json.loads(Path(str(audio) + ".flac-metadata.json").read_text(encoding="utf-8"))
            self.assertEqual(sidecar["schema"], "AudioFormatConverter.FlacMetadataSidecar")
            self.assertEqual(base64.b64decode(sidecar["archive"]["data"]), self.prefix)
            self.assertIn("\"Album\"", json.dumps(sidecar["metadata"]["format"]))
            report = self.audit(audio.parent)
            self.assertEqual(report["metadataSidecars"], "json")
            self.assertTrue(any(f.get("metadataArchive", "").endswith(".flac-metadata.json")
                                for f in report["files"]))

    def test_disabled_sidecars_fail_closed_on_metadata_output_cannot_carry(self):
        config = self.sidecar_config(ConvertToMp3="disabled", ConvertToFlac="disabled")
        self.convert(config=config, success=False)
        self.assertFalse(self.mp3().exists())
        self.track.write_bytes(self.plain)
        self.original_hash = hashlib.sha256(self.plain).digest()
        self.convert(config=config, target="flac")
        target = self.destination("flac") / self.track.name
        self.assertTrue(target.exists())
        self.assertFalse(Path(str(target) + ".flac-metadata").exists())
        self.assertEqual(self.audit(target.parent)["metadataSidecars"], "none")

    def test_config_comments_and_omitted_policies_default_to_disabled(self):
        settings = json.loads(self.config.read_text(encoding="utf-8"))
        settings["MetadataSidecars"] = {}
        config_contents = json.dumps(settings, indent=2).replace(
            '  "MetadataSidecars": {}',
            '  "MetadataSidecars": {\n'
            '    // The following line selects the archive representation.\n'
            '    "Format": "binary"\n'
            '    // Omitted target policies use the disabled default.\n'
            '  }')
        config = self.work / "commented-config.json"
        config.write_text(config_contents, encoding="utf-8")

        self.track.write_bytes(self.plain)
        self.original_hash = hashlib.sha256(self.plain).digest()
        self.convert(config=config, target="flac")
        target = self.destination("flac") / self.track.name
        self.assertTrue(target.exists())
        self.assertFalse(Path(str(target) + ".flac-metadata").exists())
        self.assertEqual(self.audit(target.parent)["metadataSidecars"], "none")

    def test_sidecar_policy_controls_no_metadata_sidecar_flag(self):
        self.track.write_bytes(self.plain)
        self.original_hash = hashlib.sha256(self.plain).digest()
        result = self.convert("--no-metadata-sidecar", target="flac", success=False)
        self.assertIn("required", result.stdout + result.stderr)
        self.assertFalse(self.destination("flac").exists())
        config = self.sidecar_config(ConvertToFlac="optional")
        self.convert("--no-metadata-sidecar", target="flac", config=config)
        target = self.destination("flac") / self.track.name
        self.assertTrue(target.exists())
        self.assertFalse(Path(str(target) + ".flac-metadata").exists())
        self.convert("--overwrite", target="flac", config=config)
        self.assertTrue(Path(str(target) + ".flac-metadata").exists())

    def test_metadata_sidecar_run_choice_overrides_policy(self):
        self.track.write_bytes(self.plain)
        self.original_hash = hashlib.sha256(self.plain).digest()
        result = self.convert("--metadata-sidecar", "none", target="flac", success=False)
        self.assertIn("required", result.stdout + result.stderr)
        self.assertFalse(self.destination("flac").exists())
        result = self.convert("--metadata-sidecar", "json", "--no-metadata-sidecar", target="flac", success=False)
        self.assertFalse(self.destination("flac").exists())
        config = self.sidecar_config(ConvertToFlac="disabled")
        before = config.read_bytes()
        self.convert("--metadata-sidecar", "json", target="flac", config=config)
        target = self.destination("flac") / self.track.name
        self.assertTrue(target.exists())
        self.assertTrue(Path(str(target) + ".flac-metadata.json").exists())
        self.assertEqual(self.audit(target.parent)["metadataSidecars"], "json")
        self.assertEqual(config.read_bytes(), before)

    def test_both_sidecar_formats_are_written_and_kept_current(self):
        config = self.sidecar_config(Format="both")
        audio = self.mp3()
        self.convert(config=config)
        binary = Path(str(audio) + ".flac-metadata")
        readable = Path(str(audio) + ".flac-metadata.json")
        self.assertEqual(binary.read_bytes(), self.prefix)
        sidecar = json.loads(readable.read_text(encoding="utf-8"))
        self.assertEqual(base64.b64decode(sidecar["archive"]["data"]), self.prefix)
        report = self.audit(audio.parent)
        self.assertEqual(report["metadataSidecars"], "both")
        entry = next(f for f in report["files"] if "metadataArchives" in f)
        self.assertEqual(sorted(Path(p).name for p in entry["metadataArchives"]),
                         sorted([binary.name, readable.name]))
        stamps = (binary.stat().st_mtime_ns, readable.stat().st_mtime_ns, audio.stat().st_mtime_ns)
        env = os.environ.copy()
        env["LOCALAPPDATA"] = str(self.work / "local-app-data")
        result = run(ARGS.converter, "convert", self.source, "--output-dir", self.output, "--config", config,
                     "--to", "mp3", "--update", env=env)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("all 1 destinations are up to date", result.stdout)
        self.assertEqual((binary.stat().st_mtime_ns, readable.stat().st_mtime_ns, audio.stat().st_mtime_ns), stamps)
        readable.unlink()
        self.convert("--update", "--unverified-output", "rebuild", config=config)
        self.assertTrue(readable.exists())
        self.assertEqual(binary.read_bytes(), self.prefix)

        self.track.write_bytes(self.plain)
        self.original_hash = hashlib.sha256(self.plain).digest()
        self.convert("--metadata-sidecar", "both", target="flac")
        target = self.destination("flac") / self.track.name
        self.assertTrue(Path(str(target) + ".flac-metadata").exists())
        self.assertTrue(Path(str(target) + ".flac-metadata.json").exists())
        self.assertEqual(self.audit(target.parent)["metadataSidecars"], "both")

    def test_invalid_sidecar_setting_is_rejected(self):
        config = self.sidecar_config(Format="xml")
        result = self.convert(config=config, success=False)
        self.assertIn("MetadataSidecars.Format", result.stdout + result.stderr)
        self.assertFalse(self.output.exists())

    def test_existing_destination_and_sidecar(self):
        self.destination().mkdir(parents=True)
        sidecar = Path(str(self.mp3()) + ".flac-metadata")
        sidecar.write_bytes(b"existing metadata")
        self.convert(success=False)
        self.assertEqual(sidecar.read_bytes(), b"existing metadata")
        self.assertFalse(self.mp3().exists())
        sidecar.unlink()
        self.mp3().write_bytes(b"existing mp3")
        self.convert(success=False)
        self.assertEqual(self.mp3().read_bytes(), b"existing mp3")

    def test_companion_collision(self):
        (self.source / (self.mp3().name + ".flac-metadata")).write_bytes(b"companion")
        self.convert(success=False)
        self.assertFalse(self.mp3().exists())

    def test_multiple_tracks_and_nested_companions(self):
        album = self.source / "album"
        album.mkdir()
        (album / "second.FLAC").write_bytes(self.fixture.read_bytes())
        (album / "folder.png").write_bytes(self.image)
        (album / "booklet.\u65e5\u672c").write_bytes(b"unchanged companion")
        result = self.convert("--log-level", "debug")
        self.assertTrue((self.destination() / "album" / "second.mp3").exists())
        self.assertEqual((self.destination() / "album" / "second.mp3.flac-metadata").read_bytes(), self.prefix)
        self.assertEqual((self.destination() / "album" / "folder.png").read_bytes(), self.image)
        self.assertEqual((self.destination() / "album" / "booklet.\u65e5\u672c").read_bytes(), b"unchanged companion")
        log_path = Path(next(line.split("Session log: ", 1)[1]
                             for line in result.stdout.splitlines() if "Session log: " in line))
        self.assertEqual(log_path.read_text(encoding="utf-8").count("Copied companion file unchanged"), 2)

    def test_mp3_omits_folders_with_audio_but_no_flac(self):
        mp3_album = self.source / "mp3 album"
        (mp3_album / "Scans").mkdir(parents=True)
        (mp3_album / "track.mp3").write_bytes(b"recognized audio extension")
        (mp3_album / "cover.jpg").write_bytes(b"mp3 album artwork")
        (mp3_album / "Scans" / "back.jpg").write_bytes(b"mp3 album scan")
        wav_album = self.source / "wav album"
        wav_album.mkdir()
        (wav_album / "track.wav").write_bytes(b"recognized convertible extension")
        (wav_album / "info.txt").write_bytes(b"wav album notes")
        flac_album = self.source / "flac album"
        (flac_album / "Artwork").mkdir(parents=True)
        (flac_album / "second.flac").write_bytes(self.fixture.read_bytes())
        (flac_album / "Artwork" / "front.jpg").write_bytes(b"flac album artwork")
        self.convert()
        self.assertFalse((self.destination() / "mp3 album").exists())
        self.assertFalse((self.destination() / "wav album").exists())
        self.assertTrue((self.destination() / "flac album" / "second.mp3").exists())
        self.assertEqual((self.destination() / "flac album" / "Artwork" / "front.jpg").read_bytes(),
                         b"flac album artwork")
        report = self.audit(self.destination())
        self.assertEqual(sorted(item["source"] for item in report["skippedUnchangedDirectories"]),
                         ["mp3 album", "wav album"])
        self.assertEqual(sorted(Path(p) for p in report["skippedAudio"]),
                         [Path("mp3 album/track.mp3"), Path("wav album/track.wav")])
        self.assertTrue((mp3_album / "cover.jpg").exists())
    def legacy(self, libraries, selection=MENU_CONVERT_MP3 + "RUN\n", *, env=None, **extra_settings):
        settings = json.loads(self.config.read_text(encoding="utf-8"))
        settings.update({"OutDirectory": str(self.output), "MediaDirectoryList": libraries})
        settings.update(extra_settings)
        return subprocess.run([str(ARGS.converter)], input=selection, cwd=self.work,
                              env=self.write_menu_config(settings, env),
                              capture_output=True, text=True, encoding="utf-8", errors="replace")

    def configure_menu_libraries(self, libraries, **extra_settings):
        settings = json.loads(self.config.read_text(encoding="utf-8"))
        settings.update({"OutDirectory": str(self.output), "MediaDirectoryList": libraries})
        settings.update(extra_settings)
        self.write_menu_config(settings)
        return self.menu_config_path

    def catalog_artifacts(self, library, artifact="catalog-json", output=None):
        key = "library-" + hashlib.sha256(library["LibraryId"].encode()).hexdigest()
        path = (output if output is not None else self.output) / artifact / key
        if os.name == "nt" and not str(path).startswith("\\\\?\\"):
            return Path("\\\\?\\" + str(path))
        return path

    def catalog_artifacts_for_source(self, source, artifact="catalog-json", output=None):
        normalized = str(Path(source).resolve())
        if os.name == "nt":
            normalized = normalized.lower()
        library_id = "adhoc:" + hashlib.sha256(normalized.encode("utf-8")).hexdigest()
        return self.catalog_artifacts({"LibraryId": library_id}, artifact, output)

    def catalog_export_for_source(self, source):
        directory = self.catalog_artifacts_for_source(source)
        return directory / f"media_out_{directory.name}_1.json"

    def test_manual_mp3_selection(self):
        second = self.work / "second"
        second.mkdir()
        (second / "two.flac").write_bytes(self.fixture.read_bytes())
        (self.source / "cover.png").write_bytes(self.image)
        libraries = [
            {"isActive": True, "mediaPath": str(self.source), "mediaName": "Library \u97f3"},
            {"isActive": True, "mediaPath": str(second), "mediaName": "Second"},
            {"isActive": False, "mediaPath": str(self.work / "missing"), "mediaName": "Inactive"}]
        result = self.legacy(libraries)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assert_summary(result, "Completed", 2, "audio files", copied=1)
        self.assertEqual(result.stdout.count("Conversion overall: 0/3 files"), 1)
        self.assertRegex(result.stdout, r"Conversion overall: 3/3 files \(100%\), .* \[done\]")
        self.assertNotIn("\x1b", result.stdout)
        self.assertNotIn("Conversion progress:", result.stdout)
        target = self.output / "converted-mp3" / "Library \u97f3" / self.mp3().name
        self.assertTrue(target.exists())
        self.assertEqual(Path(str(target) + ".flac-metadata").read_bytes(), self.prefix)
        self.assertEqual((target.parent / "cover.png").read_bytes(), self.image)
        self.assertTrue((self.output / "converted-mp3" / "Second" / "two.mp3").exists())
        self.assertFalse((self.output / "converted-mp3" / "Inactive").exists())
        before = target.read_bytes()
        result = self.legacy(libraries)
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(target.read_bytes(), before)
        self.assertEqual(hashlib.sha256(self.track.read_bytes()).digest(), self.original_hash)

    def test_menu_logs_active_source_libraries_before_preparation(self):
        second = self.work / "second"
        second.mkdir()
        inactive = self.work / "inactive-source"
        libraries = [
            {"isActive": True, "mediaPath": str(self.source), "mediaName": "First"},
            {"isActive": True, "mediaPath": str(second), "mediaName": "Second"},
            {"isActive": False, "mediaPath": str(inactive), "mediaName": "Inactive"}]
        for action, selection in (
                ("convert", "1\nBACK\n0\n"),
                ("catalog", "2\nBACK\n0\n"),
                ("duplicates", "3\nBACK\n0\n"),
                ("repair", "4\nBACK\n0\n"),
                ("more-tools", "5\n1\nBACK\n0\n")):
            with self.subTest(action=action):
                result = self.legacy(libraries, selection)
                lines = [line for line in result.stdout.splitlines() if "Source library [" in line]
                self.assertEqual(len(lines), 2, result.stdout + result.stderr)
                self.assertIn(str(self.source), lines[0])
                self.assertIn(str(second), lines[1])
                self.assertNotIn(str(inactive), result.stdout)
                self.assertFalse(self.output.exists())

    def test_menu_descriptions_exit_eof_and_invalid_selections(self):
        libraries = [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}]
        for selection in ("0\n", "", "\n", "12\nx\n5\n 0 \n"):
            result = self.legacy(libraries, selection)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertFalse(self.output.exists())
            self.assertEqual(hashlib.sha256(self.track.read_bytes()).digest(), self.original_hash)
            for description in ("1 - Convert library", "2 - Catalog library",
                                "3 - Find duplicate albums", "4 - Inspect & repair files",
                                "5 - More tools", "0 - Exit without running an action",
                                "? - Help"):
                self.assertIn(description, result.stdout)
            self.assertNotIn("Operation preview:", result.stdout)
            if selection != "12\nx\n5\n 0 \n":
                self.assertNotIn("      Input:", result.stdout)
                self.assertNotIn("      Output:", result.stdout)
                self.assertNotIn("      Changes:", result.stdout)
            if selection == "12\nx\n5\n 0 \n":
                self.assertIn("More tools", result.stdout)
                self.assertIn("Invalid selection", result.stdout)

    def test_menu_help_displays_details_without_preparing_actions(self):
        result = self.legacy(
            [{"isActive": True, "mediaPath": str(self.work / "missing"), "mediaName": "Library"}],
            "?\n0\n")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        for description in ("Convert library", "Catalog library", "Find duplicate albums",
                            "Inspect & repair files", "shared SQLite catalog",
                            "JSON batches can be exported", "Source audio is read-only.",
                            "Input:", "Output:", "Changes:"):
            self.assertIn(description, result.stdout)
        self.assertNotIn("Operation preview:", result.stdout)
        self.assertNotIn("===Loading album collection from storage===", result.stdout)
        self.assertFalse(self.output.exists())

    def test_menu_shows_only_selected_action_details_before_preview(self):
        result = self.legacy(
            [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}],
            "1\n2\n" + DEFAULT_MP3_SETTINGS + "EXIT\n")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("metadata sidecars:", result.stdout)
        self.assertIn(".flac-metadata", result.stdout)
        self.assertNotIn("Available scanned collections", result.stdout)
        self.assertNotIn("SQLite is the primary store", result.stdout)
        self.assertLess(result.stdout.index("Operation preview: FLAC to MP3"),
                        result.stdout.index("Input:"))
        self.assertEqual(result.stdout.count("Type RUN to run"), 1)
        self.assertFalse(self.output.exists())
        self.assertEqual(hashlib.sha256(self.track.read_bytes()).digest(), self.original_hash)

    def test_back_and_exit_from_each_action_leave_files_unchanged(self):
        album = self.source / "album"
        album.mkdir()
        (album / "one.flac").write_bytes(self.fixture.read_bytes())
        libraries = [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}]
        result = self.legacy(libraries, "2\n\nRUN\n")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

        def snapshot():
            files = {path: path.read_bytes() for root in (self.source, self.output)
                     for path in root.rglob("*")
                     if path.is_file() and path != self.catalog_database}
            if self.catalog_database.exists():
                with closing(sqlite3.connect(self.catalog_database)) as connection:
                    files[self.catalog_database] = {
                        "libraries": connection.execute(
                            "SELECT library_uid,generation,lifecycle_state FROM libraries "
                            "ORDER BY library_uid").fetchall(),
                        "runs": connection.execute(
                            "SELECT run_id,status,album_count,file_count FROM catalog_runs "
                            "ORDER BY run_id").fetchall(),
                        "files": connection.execute(
                            "SELECT library_id,relative_path,removed_reason FROM files "
                            "ORDER BY library_id,relative_path").fetchall(),
                    }
            return {path: hashlib.sha256(contents).hexdigest()
                    if isinstance(contents, bytes) else contents
                    for path, contents in files.items()}

        before = snapshot()
        cases = (
            ("convert-flac", lambda response: "1\n1\n\n" + response),
            ("catalog", lambda response: "2\n\n" + response),
            ("duplicates", lambda response: "3\n" + response),
            ("repair", lambda response: "4\n2\n" + response),
        )
        for action, make_input in cases:
            for response in (" \tBACK \t\n0\n", "EXIT\n", "BACK\n"):
                result = self.legacy(libraries, make_input(response))
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                after = snapshot()
                changed = {path: (before.get(path), after.get(path))
                           for path in before.keys() | after.keys()
                           if before.get(path) != after.get(path)}
                changed_paths = [str(path.relative_to(self.work)) for path in changed]
                database_delta = None
                if self.catalog_database in changed:
                    old_catalog, new_catalog = before[self.catalog_database], after[self.catalog_database]
                    database_delta = {
                        "run_counts": (len(old_catalog["runs"]), len(new_catalog["runs"])),
                        "library_generations": (
                            [row[1] for row in old_catalog["libraries"]],
                            [row[1] for row in new_catalog["libraries"]]),
                    }
                self.assertEqual(changed_paths, [],
                                 f"{action} with {response!r} changed files: {changed_paths}; "
                                 f"catalog delta: {database_delta}")
                self.assertNotIn("Completion summary:", result.stdout)
                if action == "duplicates":
                    self.assertIn("Toggle collection numbers", result.stdout)
                self.assertGreaterEqual(result.stdout.count("Select run option"), 1)
        more_tools = self.legacy(libraries, "5\n0\n0\n")
        self.assertEqual(more_tools.returncode, 0, more_tools.stdout + more_tools.stderr)
        self.assertIn("More tools", more_tools.stdout)
        self.assertEqual(snapshot(), before)
        self.assertFalse((self.output / "converted-mp3").exists())
        self.assertTrue(self.catalog_database.is_file())

    def test_back_from_flac_preview_can_select_mp3_without_replacing_sources(self):
        result = self.legacy(
            [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}],
            "1\n1\n\nBACK\n?\n1\n2\n" + DEFAULT_MP3_SETTINGS + "RUN\n")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(result.stdout.count("Select run option"), 2)
        self.assertTrue((self.output / "converted-mp3" / "Library" / self.mp3().name).exists())
        self.assertEqual(hashlib.sha256(self.track.read_bytes()).digest(), self.original_hash)
        self.assertNotIn("Type REPLACE to run", result.stdout)
        self.assertEqual(result.stdout.count("Type RUN to run"), 2)
        self.assertNotIn("Processing album folder:", result.stdout)

    def test_menu_retries_then_runs_selected_action(self):
        result = self.legacy(
            [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}],
            "16\ninvalid\n1\n2\n" + DEFAULT_MP3_SETTINGS + "RUN\n")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertTrue((self.output / "converted-mp3" / "Library" / self.mp3().name).exists())

    def test_manual_flac_defaults_to_cancel(self):
        libraries = [
            {"isActive": True, "mediaPath": str(self.source), "mediaName": "Active library"},
            {"isActive": False, "mediaPath": str(self.work / "inactive"), "mediaName": "Inactive"}]
        for response in ("\n", "", "no\n", "y\n", "replace\n", "REPLACE extra\n"):
            selection = "1\n1\n\n" + response
            result = self.legacy(libraries, selection)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("Cancelled. No action was started", result.stdout)
            preview = result.stdout.split("Operation preview:", 1)[1]
            self.assertIn(str(self.source), preview)
            self.assertIn("Active library", preview)
            self.assertNotIn(str(self.work / "inactive"), preview)
            self.assertIn("[Cancel]", preview)
            self.assertNotIn("Processing album folder:", result.stdout)
            self.assertEqual(hashlib.sha256(self.track.read_bytes()).digest(), self.original_hash)
            self.assertEqual(list(self.source.iterdir()), [self.track])
            self.assertFalse(self.output.exists())

    def test_manual_flac_requires_confirmation_and_preserves_sources(self):
        libraries = [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}]
        result = self.legacy(libraries, "1\n1\n\n \tRUN \t\n")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assert_summary(result, "Completed", 1, "audio files")
        target = self.output / "normalized-flac" / "Library" / self.track.name
        self.assertIn("Output location: " + str(target.parent), result.stdout)
        self.assertEqual(hashlib.sha256(self.track.read_bytes()).digest(), self.original_hash)
        audio = self.probe(target)["streams"][0]
        self.assertEqual((audio["codec_name"], audio["sample_rate"], audio["bits_per_raw_sample"]),
                         ("flac", "44100", "16"))
        self.assertEqual(list(self.source.iterdir()), [self.track])
        self.assertEqual(Path(str(target) + ".flac-metadata").read_bytes(), self.prefix)

    def test_manual_flac_without_active_libraries_fails(self):
        result = self.legacy([{"isActive": False, "mediaPath": str(self.source)}], "1\nREPLACE\n")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("at least one active", result.stdout + result.stderr)
        self.assertNotIn("Type REPLACE", result.stdout)
        self.assertEqual(hashlib.sha256(self.track.read_bytes()).digest(), self.original_hash)

    @unittest.skipUnless(os.name == "nt", "Windows extended paths and inherited working directory")
    def test_manual_flac_extended_output_paths(self):
        libraries = [{"isActive": True, "mediaPath": "\\\\?\\" + str(self.source),
                      "mediaName": "Library"}]
        for long_path in (False, True):
            output = self.output
            if long_path:
                output = output / ("a" * 90) / ("b" * 90) / ("c" * 90)
            extended_output = Path("\\\\?\\" + str(output))
            with self.subTest(long_path=long_path):
                try:
                    result = self.legacy(libraries, MENU_CONVERT_FLAC + "RUN\n",
                                         OutDirectory=str(extended_output))
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                    self.assert_summary(result, "Completed", 1, "audio files")
                    directory = extended_output / "normalized-flac" / "Library"
                    audio = self.probe(directory / self.track.name)["streams"][0]
                    self.assertEqual((audio["codec_name"], audio["sample_rate"], audio["bits_per_raw_sample"]),
                                     ("flac", "44100", "16"))
                    self.assertEqual(self.audit(directory)["status"], "completed")
                    self.assertEqual(hashlib.sha256(self.track.read_bytes()).digest(), self.original_hash)
                finally:
                    if long_path and extended_output.exists():
                        shutil.rmtree(extended_output)

    @unittest.skipUnless(os.name == "nt", "Windows near-MAX_PATH conversion output")
    def test_manual_flac_near_max_path_uses_extended_temporary_paths(self):
        output_root = self.work / "near-max-output"
        while len(str(output_root / "normalized-flac" / "Library")) < 235:
            missing = 235 - len(str(output_root / "normalized-flac" / "Library"))
            output_root /= "p" * min(100, missing - 1)
        destination = output_root / "normalized-flac" / "Library"
        self.assertEqual(len(str(destination)), 235)
        nested_source = self.source / "nested" / "deeper"
        nested_source.mkdir(parents=True)
        nested_track = nested_source / self.track.name
        self.track.rename(nested_track)

        try:
            result = self.legacy(
                [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}],
                MENU_CONVERT_FLAC + "RUN\n", OutDirectory=str(output_root))
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assert_summary(result, "Completed", 1, "audio files")
            self.assertEqual(self.audit(destination)["status"], "completed")
            extended_destination = Path("\\\\?\\" + str(destination))
            self.assertTrue((extended_destination / "nested" / "deeper" / self.track.name).is_file())
            self.assertEqual(hashlib.sha256(nested_track.read_bytes()).digest(), self.original_hash)
        finally:
            nested_track.rename(self.track)
            (self.source / "nested" / "deeper").rmdir()
            (self.source / "nested").rmdir()
            extended_output = Path("\\\\?\\" + str(output_root))
            if extended_output.exists():
                shutil.rmtree(extended_output)

    def test_m4a_default_stream_tags_do_not_fail_flac_preservation_audit(self):
        source = self.work / "m4a-source"
        source.mkdir()
        track = source / "track.m4a"
        checked(ARGS.ffmpeg, "-v", "error", "-f", "lavfi", "-i",
                "sine=frequency=997:sample_rate=48000:duration=1.3", "-ac", "2",
                "-c:a", "alac", "-sample_fmt", "s32p", "-bits_per_raw_sample", "24",
                "-metadata", "title=Generated MP4 tags", "-metadata", "album=Test album",
                track)
        probe = self.probe(track)
        stream_tags = probe["streams"][0].get("tags", {})
        self.assertEqual(stream_tags.get("handler_name"), "SoundHandler")
        format_tags = probe.get("format", {}).get("tags", {})
        generated_names = {"handler_name", "language", "vendor_id", "major_brand",
                           "minor_version", "compatible_brands"}
        expected_normalized = generated_names.intersection(stream_tags) | generated_names.intersection(format_tags)
        source_hash = hashlib.sha256(track.read_bytes()).digest()

        result = run(ARGS.converter, "convert", source, "--output-dir", self.output,
                     "--config", self.config, "--to", "flac")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        destination = self.output / "normalized-flac" / source.name
        report = self.audit(destination)
        self.assertEqual(report["status"], "completed")
        resources = report["files"][0]["resources"]
        normalized_names = {item["name"] for item in resources if item["status"] == "Normalized"}
        self.assertTrue(expected_normalized <= normalized_names, expected_normalized - normalized_names)
        self.assertFalse(any(item["fatal"] for item in resources))
        self.assertEqual(hashlib.sha256(track.read_bytes()).digest(), source_hash)

    def test_aac_m4a_at_cd_sample_rate_converts_with_lossy_warning(self):
        source = self.work / "aac-source"
        source.mkdir()
        track = source / "track.m4a"
        self.make_aac_m4a(track, 44100)
        source_stream = self.probe(track)["streams"][0]
        self.assertEqual((source_stream["codec_name"], source_stream["sample_rate"]), ("aac", "44100"))
        source_hash = hashlib.sha256(track.read_bytes()).digest()
        output = self.work / "aac-output"

        result = run(ARGS.converter, "convert", source, "--output-dir", output,
                     "--config", self.config, "--to", "flac")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        logs = result.stdout + result.stderr
        self.assertIn("AAC source", logs)
        self.assertIn("cannot restore quality lost during AAC encoding", logs)
        destination = output / "normalized-flac" / source.name
        audio = self.probe(destination / "track.flac")["streams"][0]
        self.assertEqual((audio["codec_name"], audio["sample_rate"], audio["bits_per_raw_sample"]),
                         ("flac", "44100", "16"))
        self.assertEqual(self.audit(destination)["status"], "completed")
        self.assertEqual(hashlib.sha256(track.read_bytes()).digest(), source_hash)

    def test_aac_m4a_below_cd_sample_rate_is_rejected(self):
        source = self.work / "low-rate-aac-source"
        source.mkdir()
        track = source / "track.m4a"
        self.make_aac_m4a(track, 32000)
        source_stream = self.probe(track)["streams"][0]
        self.assertEqual((source_stream["codec_name"], source_stream["sample_rate"]), ("aac", "32000"))
        source_hash = hashlib.sha256(track.read_bytes()).digest()
        output = self.work / "low-rate-aac-output"

        result = run(ARGS.converter, "convert", source, "--output-dir", output,
                     "--config", self.config, "--to", "flac")
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("sample rate 32000 Hz is below 44100 Hz", result.stdout + result.stderr)
        self.assertFalse(list(output.rglob("*.flac")))
        self.assertEqual(hashlib.sha256(track.read_bytes()).digest(), source_hash)

    def test_mp3_preview_cancel_and_cross_library_preflight(self):
        (self.source / "cover.png").write_bytes(self.image)
        libraries = [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}]
        result = self.legacy(libraries, MENU_CONVERT_MP3 + "\n")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("Operation preview: FLAC to MP3", result.stdout)
        self.assertIn("Audio files: 1; companions: 1; metadata sidecars: 1", result.stdout)
        self.assertIn("Existing destinations: 0; duplicate destinations: 0", result.stdout)
        self.assertIn("Quality: LAME VBR 0", result.stdout)
        self.assertFalse(self.output.exists())
        second = self.work / "second"
        second.mkdir()
        (second / "two.flac").write_bytes(self.fixture.read_bytes())
        blocked = self.output / "converted-mp3" / "Second" / "two.mp3"
        blocked.parent.mkdir(parents=True)
        blocked.write_bytes(b"existing output")
        libraries.append({"isActive": True, "mediaPath": str(second), "mediaName": "Second"})
        result = self.legacy(libraries)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("Existing destinations: 1", result.stdout)
        self.assertNotIn(str(blocked), result.stdout)
        self.assertIn(str(blocked), self.session_log(result))
        self.assertFalse((self.output / "converted-mp3" / "Library").exists())
        self.assertEqual(blocked.read_bytes(), b"existing output")

    def test_flac_preview_collision_never_converts(self):
        checked(ARGS.ffmpeg, "-v", "error", "-i", self.track, "-c:a", "pcm_s16le",
                self.track.with_suffix(".wav"))
        result = self.legacy(
            [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}],
            MENU_CONVERT_FLAC + "RUN\n")
        self.assertNotEqual(result.returncode, 0)
        self.assertNotIn("COLLISION:", result.stdout)
        self.assertIn("duplicate destinations: 1", result.stdout)
        self.assertIn("overwrite cannot resolve these conflicts", result.stdout)
        self.assertIn("COLLISION:", self.session_log(result))
        self.assertNotIn("Type REPLACE", result.stdout)
        self.assertEqual(hashlib.sha256(self.track.read_bytes()).digest(), self.original_hash)

    def test_catalog_cancellation_precedes_scan_and_publishes_shared_database(self):
        self.track.unlink()
        album = self.source / "album"
        album.mkdir()
        (album / "one.flac").write_bytes(self.fixture.read_bytes())
        libraries = [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}]
        result = self.legacy(libraries, "2\nBACK\n")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("Back to menu. No action was started.", result.stdout)
        self.assertFalse(self.output.exists())
        self.assertFalse(self.catalog_database.exists())

        result = self.legacy(libraries, "2\n\nRUN\n")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assert_summary(result, "Completed", 1, "libraries cataloged")
        self.assertEqual(result.stdout.count("Discovering folders and collecting tracks..."), 1)
        self.assertRegex(result.stdout, r"Scan discovery: \d+ entries \(total unknown\), \d+ folders, .* \[done\]")
        self.assertRegex(result.stdout, r"Scan track collection: 1 tracks \(total unknown\), 1 albums, .* \[done\]")
        self.assertFalse(self.catalog_artifacts(libraries[0]).exists())
        self.assertTrue(self.catalog_database.is_file())
        self.assertEqual(libraries[0]["LibraryId"], str(uuid.uuid5(
            uuid.NAMESPACE_URL, self.source.resolve().as_uri())))
        with closing(sqlite3.connect(self.catalog_database)) as connection:
            self.assertEqual(connection.execute("PRAGMA user_version").fetchone()[0], 3)
            self.assertEqual(connection.execute(
                "SELECT library_uid FROM libraries").fetchone()[0], libraries[0]["LibraryId"])
            self.assertEqual(connection.execute("SELECT COUNT(*) FROM files").fetchone()[0], 1)
        result = self.legacy(libraries, "2\nJSON\n\nRUN\n")
        self.assertEqual(result.returncode, 0)
        self.assertEqual(result.stdout.count("Discovering folders and collecting tracks..."), 1)
        [json_path] = self.catalog_artifacts(libraries[0]).glob("media_out_*.json")
        self.assertEqual(len(json.loads(json_path.read_text(encoding="utf-8"))), 1)

        result = self.legacy(libraries, "3\nALL\nRUN\n")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("Operation preview: find duplicate albums", result.stdout)
        self.assertIn("Source: shared SQLite catalog", result.stdout)
        self.assertIn("Selected collections: Library", result.stdout)
        self.assertNotIn("Finding duplicated albums...", result.stdout)
        result = self.legacy(libraries, "3\nALL\nRUN\nRUN\n")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assert_summary(result, "Completed", 0, "duplicate pairs processed")
        self.assertIn("Output: console reports and matching album folders", result.stdout)
        self.assertIn("Finding duplicated albums...", result.stdout)
        with closing(sqlite3.connect(self.catalog_database)) as connection:
            self.assertEqual(connection.execute("PRAGMA user_version").fetchone()[0], 3)
            self.assertEqual(connection.execute("SELECT COUNT(*) FROM files").fetchone()[0], 1)
            self.assertEqual(connection.execute(
                "SELECT COUNT(*) FROM libraries WHERE library_uid=?",
                (libraries[0]["LibraryId"],)).fetchone()[0], 1)

    def test_catalog_connects_menu_and_cli_duplicates(self):
        self.track.unlink()
        libraries = [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}]
        for name in ("first", "second"):
            album = self.source / name
            album.mkdir()
            (album / "track.flac").write_bytes(self.fixture.read_bytes())
        original = {path: path.read_bytes() for path in self.source.rglob("*") if path.is_file()}
        scanned = self.legacy(libraries, "2\nJSON\n\nRUN\n")
        self.assertEqual(scanned.returncode, 0, scanned.stdout + scanned.stderr)
        report = self.work / "duplicates.json"
        duplicates = run(ARGS.converter, "duplicates", "--library-id", libraries[0]["LibraryId"],
                         "--report", report, "--config", self.menu_config_path)
        self.assertEqual(duplicates.returncode, 0, duplicates.stdout + duplicates.stderr)
        self.assertIn("Found 1 duplicate album pair(s) in 1 group(s)", duplicates.stdout)
        preview = self.legacy(libraries, "3\nALL\nRUN\n")
        self.assertEqual(preview.returncode, 0, preview.stdout + preview.stderr)
        self.assertIn("Source: shared SQLite catalog", preview.stdout)
        self.assertIn("Matching policy: duration tolerance", preview.stdout)
        self.assertIn("Selected collections: Library", preview.stdout)
        self.assertIn(str(self.output / "quarantine"), preview.stdout)
        with closing(sqlite3.connect(self.catalog_database)) as connection:
            self.assertEqual(connection.execute("PRAGMA user_version").fetchone()[0], 3)
            self.assertEqual(connection.execute("SELECT COUNT(*) FROM files").fetchone()[0], 2)
            self.assertEqual(connection.execute(
                "SELECT library_uid FROM libraries").fetchone()[0], libraries[0]["LibraryId"])
        self.assertEqual({path: path.read_bytes() for path in self.source.rglob("*") if path.is_file()}, original)

    def test_duplicates_on_empty_committed_library_succeed_with_no_groups(self):
        self.track.unlink()
        libraries = [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}]
        scanned = self.legacy(libraries, "2\nJSON\n\nRUN\n")
        self.assertEqual(scanned.returncode, 0, scanned.stdout + scanned.stderr)
        report = self.work / "empty-duplicates.json"
        duplicates = run(ARGS.converter, "duplicates", "--library-id", libraries[0]["LibraryId"],
                         "--report", report, "--config", self.menu_config_path)
        self.assertEqual(duplicates.returncode, 0, duplicates.stdout + duplicates.stderr)
        written = json.loads(report.read_text(encoding="utf-8"))
        self.assertEqual(written["status"], "completed")
        self.assertEqual(written["groups"], [])
        [collection] = written["context"]["collections"]
        self.assertEqual((collection["libraryId"], collection["albums"], collection["groups"]),
                         (libraries[0]["LibraryId"], 0, 0))
        self.assertTrue(collection["catalogRunId"], collection)
        menu = self.legacy(libraries, "3\nALL\nRUN\n")
        self.assertEqual(menu.returncode, 0, menu.stdout + menu.stderr)
        unknown = run(ARGS.converter, "duplicates", "--library-id", str(uuid.uuid4()),
                      "--config", self.menu_config_path)
        self.assertNotEqual(unknown.returncode, 0, unknown.stdout + unknown.stderr)
        self.assertEqual(list(self.source.rglob("*")), [])

    def test_menu_preset_preview_keeps_configured_defaults(self):
        libraries = [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}]
        preview = self.legacy(libraries, "1\nPRESET\n1\n" + DEFAULT_MP3_SETTINGS + "\n")
        self.assertEqual(preview.returncode, 0, preview.stdout + preview.stderr)
        self.assertIn("Preset: portable-mp3", preview.stdout)
        self.assertIn("Quality: LAME VBR 2; multichannel stereo downmix enabled", preview.stdout)
        self.assertIn("Conversion profile fingerprint:", preview.stdout)
        self.assertFalse((self.output / "converted-mp3").exists())

    def test_menu_repair_can_inspect_only_the_selected_subtree(self):
        self.track.unlink()
        for name in ("ChosenCase", "Outside"):
            album = self.source / name
            album.mkdir()
            (album / "track.flac").write_bytes(self.fixture.read_bytes())
        other = self.work / "other-source"
        other.mkdir()
        (other / "track.flac").write_bytes(self.fixture.read_bytes())
        libraries = [{"isActive": root == other, "mediaPath": str(root), "mediaName": root.name}
                     for root in (self.source, other)]
        before = {path: path.read_bytes() for root in (self.source, other) for path in root.rglob("*.flac")}
        result = self.legacy(libraries, "4\nLIBRARIES\n1\nSUBTREE\nChosenCase\n1\n")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn(f"Input: {self.source / 'ChosenCase'}", result.stdout)
        self.assertEqual(result.stdout.count("FLAC/MP3 files inspected: 1"), 1)
        self.assertNotIn(f"Input: {other}", result.stdout)
        self.assertFalse((self.output / "repaired-metadata").exists())
        self.assertEqual({path: path.read_bytes() for root in (self.source, other)
                          for path in root.rglob("*.flac")}, before)

    def test_worker_partial_catalog_preserves_excluded_rows_and_full_export(self):
        source = self.work / "scope-source"
        output = self.work / "scope-output"
        config = self.work / "scope-config.json"
        library_id = str(uuid.uuid4())
        for folder in ("keep", "omit", "omitted"):
            (source / folder).mkdir(parents=True)
            (source / folder / "track.flac").write_bytes(self.fixture.read_bytes())
        settings = json.loads(self.config.read_text(encoding="utf-8"))
        settings.update(OutDirectory=str(output), MediaDirectoryList=[
            {"LibraryId": library_id, "mediaName": "Scope", "mediaPath": str(source), "isActive": True}
        ])
        config.write_text(json.dumps(settings), encoding="utf-8")

        def request(operation, mode="run", env=None, **parameters):
            payload = {"protocolVersion": 1, "requestId": "scope-request", "type": mode,
                       "operation": operation, "parameters": {
                           "configPath": str(config), "outputDirectory": str(output), **parameters}}
            result = subprocess.run([str(ARGS.converter), "--worker"], input=json.dumps(payload) + "\n",
                                    capture_output=True, text=True, encoding="utf-8",
                                    env=env or self.config_environment(), timeout=180)
            return [json.loads(line) for line in result.stdout.splitlines()]

        def successful(events):
            self.assertTrue(any(item["type"] == "completed" and item["status"] == "succeeded"
                                for item in events), events)

        successful(request("catalog", inputPath=library_id, exportJson=True))
        full_manifest, = (output / "catalog-json").glob("*/scan-manifest.json")
        full_manifest_bytes = full_manifest.read_bytes()
        db = self.catalog_database

        def snapshot():
            with closing(sqlite3.connect(db)) as connection:
                return (
                    dict(connection.execute("SELECT relative_path,last_seen_run FROM files")),
                    dict(connection.execute("SELECT relative_path,removed_run FROM files")),
                    connection.execute("SELECT latest_full_run_id FROM library_status").fetchone()[0],
                    connection.execute("PRAGMA user_version").fetchone()[0],
                )

        before = snapshot()
        self.assertEqual(before[3], 3)
        (source / "omit" / "track.flac").unlink()
        (source / "omit").rmdir()
        (source / "keep" / "track.flac").unlink()
        rejected = request("catalog", inputPath=library_id, excludedFolders=["omit"], exportJson=True)
        self.assertFalse(any(event.get("status") == "succeeded" for event in rejected), rejected)
        self.assertEqual(before, snapshot())
        successful(request("catalog", inputPath=library_id, excludedFolders=["omit"], exportJson=True,
                           allowMassRemoval=True))
        after = snapshot()
        self.assertEqual(after[2:], (before[2], 4))
        self.assertEqual(after[0]["omit/track.flac"], before[0]["omit/track.flac"])
        self.assertIsNone(after[1]["omit/track.flac"])
        self.assertIsNotNone(after[1]["keep/track.flac"])
        self.assertNotEqual(after[0]["omitted/track.flac"], before[0]["omitted/track.flac"])
        self.assertEqual(full_manifest.read_bytes(), full_manifest_bytes)
        scoped_manifest, = (output / "catalog-reports").glob("*/partial/*/scan-manifest.json")
        self.assertEqual(json.loads(scoped_manifest.read_text(encoding="utf-8"))["excludedFolders"], ["omit"])
        physical = request("listSourceFolders", inputPath=str(source))
        saved = request("listSourceFolders", libraryId=library_id)
        successful(physical)
        successful(saved)
        def folders(events):
            return next(json.loads(event["text"])["sourceFolders"] for event in events
                        if event.get("type") == "output" and event["text"].startswith('{"sourceFolders":'))

        self.assertEqual(folders(physical), ["keep", "omitted"])
        self.assertEqual(folders(saved), ["omit", "omitted"])
        self.assertEqual((source / "omitted" / "track.flac").read_bytes(), self.fixture.read_bytes())
        export = request("exportCatalogCsv", mode="preview", libraryIds=[library_id],
                         catalogExcludedFolders={library_id: ["omit"]})
        successful(export)
        preview = next(json.loads(event["text"]) for event in export
                       if event.get("type") == "output" and '"matchingTrackCount":' in event["text"])
        self.assertEqual(preview["matchingTrackCount"], 1)

        (source / "keep" / "included.flac").write_bytes(self.fixture.read_bytes())
        successful(request("convert", inputPath=str(source), target="flac", excludedFolders=["omitted"]))
        self.assertEqual([path.name for path in output.rglob("*.flac")], ["included.flac"])
        successful(request("convert", inputPath=str(source), target="flac", update=True))
        excluded_output, = output.rglob("track.flac")
        excluded_bytes = excluded_output.read_bytes()
        excluded_mtime = excluded_output.stat().st_mtime_ns
        successful(request("convert", inputPath=str(source), target="flac", update=True,
                           excludedFolders=["omitted"]))
        self.assertEqual(excluded_output.read_bytes(), excluded_bytes)
        self.assertEqual(excluded_output.stat().st_mtime_ns, excluded_mtime)
        successful(request("catalog", inputPath=library_id, allowMassRemoval=True))
        reset = snapshot()
        self.assertNotEqual(reset[2], before[2])
        self.assertIsNotNone(reset[1]["omit/track.flac"])

        invalid = request("catalog", inputPath=library_id, excludedFolders=["keep/../omit"])
        self.assertTrue(any(item["type"] == "error" and "root-relative" in item["message"]
                            for item in invalid), invalid)

        paused = request("catalog", inputPath=library_id, excludedFolders=["omitted"], exportJson=True,
                         env=self.job_environment(PAUSE_AFTER_DISCOVERY=1))
        self.assertTrue(any(item["type"] == "completed" and item["status"] == "paused"
                            for item in paused), paused)
        job_env = self.job_environment()
        record, = self.job_records(job_env)
        resumed = run(ARGS.converter, "resume", record["jobId"], env=job_env)
        self.assertEqual(resumed.returncode, 0, resumed.stdout + resumed.stderr)
        after_resume = snapshot()
        self.assertEqual(after_resume[0]["omitted/track.flac"], reset[0]["omitted/track.flac"])
        self.assertNotEqual(after_resume[0]["keep/included.flac"], reset[0]["keep/included.flac"])

    def test_worker_lists_only_complete_catalogs_and_matches_selected_catalog_set(self):
        output = self.work / "out"
        config = self.work / "multi-catalog-config.json"
        libraries = []
        source_snapshots = {}
        for name in ("A", "D", "C"):
            source = self.work / name
            source.mkdir()
            libraries.append({
                "LibraryId": str(uuid.uuid4()),
                "isActive": True, "mediaPath": str(source), "mediaName": name})
            if name != "C":
                for album_name in ("copy-one", "copy-two"):
                    album = source / album_name
                    album.mkdir()
                    (album / "track.flac").write_bytes(self.fixture.read_bytes())
            source_snapshots[source] = {
                path.relative_to(source): path.read_bytes()
                for path in source.rglob("*") if path.is_file()
            }
        settings = json.loads(self.config.read_text(encoding="utf-8"))
        settings.update(OutDirectory=str(output), MediaDirectoryList=libraries)
        config.write_text(json.dumps(settings), encoding="utf-8")

        for name in ("A", "D"):
            cataloged = run(ARGS.converter, "catalog", self.work / name,
                            "--output-dir", output, "--config", config, "--store", "json",
                            env=self.config_environment())
            self.assertEqual(cataloged.returncode, 0, cataloged.stdout + cataloged.stderr)

        def worker_request(request_id, operation, parameters):
            payload = {"protocolVersion": 1, "requestId": request_id, "type": "run",
                       "operation": operation, "parameters": parameters}
            offline_source = source.with_name("csv-source-offline")
            source.rename(offline_source)
            try:
                result = subprocess.run([str(ARGS.converter), "--worker"], input=json.dumps(payload) + "\n",
                                        capture_output=True, text=True, encoding="utf-8",
                                        env=self.config_environment(), timeout=180)
            finally:
                offline_source.rename(source)
            self.assertEqual(result.returncode, 0, result.stderr)
            events = [json.loads(line) for line in result.stdout.splitlines()]
            return events, "".join(event.get("text", "") for event in events
                                   if event.get("type") == "output" and event.get("requestId") == request_id)

        inventory_events, inventory_text = worker_request("inventory", "listCatalogs", {
            "outputDirectory": str(output), "configPath": str(config),
        })
        ready = next(event for event in inventory_events if event["type"] == "ready")
        self.assertIn("listCatalogs", ready["capabilities"])
        self.assertIn("catalogs.inventory.v1", ready["features"])
        records = [json.loads(line) for line in inventory_text.splitlines() if line.startswith("{")]
        by_name = {record["name"]: record for record in records}
        self.assertEqual(set(by_name), {"A", "D", "C"}, (inventory_text, inventory_events))
        self.assertEqual({name: by_name[name]["status"] for name in ("A", "D", "C")},
                         {"A": "ready", "D": "ready", "C": "not-scanned"}, records)
        self.assertTrue(all(by_name[name]["contentKey"] for name in ("A", "D")))
        self.assertEqual({entry["name"]: entry["libraryId"] for entry in records},
                         {library["mediaName"]: library["LibraryId"] for library in libraries})
        self.assertEqual(len({entry["catalogPath"] for entry in records}), 1)
        self.assertEqual([(by_name[name]["albumCount"], by_name[name]["trackCount"])
                          for name in ("A", "D")], [(2, 2), (2, 2)])

        report_path = self.work / "selected-collections-duplicates.json"
        reserved_old_temp = Path(str(report_path) + ".partial")
        reserved_old_temp.write_text("must remain untouched", encoding="utf-8")
        selected_events, _ = worker_request("selected", "duplicates", {
            "libraryIds": [by_name[name]["libraryId"] for name in ("A", "D")],
            "reportPath": str(report_path),
            "configPath": str(config),
        })
        completed = next(event for event in selected_events
                         if event.get("type") == "completed" and event.get("requestId") == "selected")
        self.assertEqual(completed["status"], "succeeded", selected_events)
        self.assertEqual(reserved_old_temp.read_text(encoding="utf-8"), "must remain untouched")
        report = json.loads(report_path.read_text(encoding="utf-8"))
        self.assertEqual(len(report["groups"]), 1)
        self.assertEqual(len(report["groups"][0]["albums"]), 4)
        context = report["context"]
        self.assertTrue(context["createdUtc"])
        self.assertEqual({c["libraryId"] for c in context["collections"]},
                         {by_name[name]["libraryId"] for name in ("A", "D")})
        self.assertEqual([(c["albums"], c["tracks"], c["albumsInGroups"], c["groups"])
                          for c in context["collections"]], [(2, 2, 2, 1), (2, 2, 2, 1)], context)
        self.assertTrue(all(c["sourcePath"] for c in context["collections"]), context)
        self.assertTrue(all(c["catalogRunId"] and c["catalogCommittedUtc"] and c["catalogProfile"]
                            and c["catalogGeneration"] >= 1 for c in context["collections"]), context)
        self.assertEqual(context["matching"]["minMatchingTracks"] >= 1, True)

        key = "library-" + hashlib.sha256(by_name["D"]["libraryId"].encode()).hexdigest()
        damaged_batch = next((output / "catalog-json" / key).glob("media_out_*.json"))
        original_batch = damaged_batch.read_bytes()
        changed_batch = original_batch.replace(b"copy-one", b"copy-uno")
        self.assertNotEqual(changed_batch, original_batch)
        self.assertEqual(len(changed_batch), len(original_batch))
        damaged_batch.write_bytes(changed_batch)
        _, inventory_text = worker_request("changed-inventory", "listCatalogs", {
            "outputDirectory": str(output), "configPath": str(config),
        })
        changed = {record["name"]: record for record in
                   (json.loads(line) for line in inventory_text.splitlines() if line.startswith("{"))}
        self.assertEqual(changed, by_name)
        damaged_batch.write_bytes(original_batch)
        for source, before in source_snapshots.items():
            self.assertEqual(before, {
                path.relative_to(source): path.read_bytes()
                for path in source.rglob("*") if path.is_file()
            })

    def test_worker_saved_catalog_management_preserves_backup_and_explains_overlap(self):
        source = self.work / "managed-library"
        child = source / "nested-library"
        album = source / "album"
        album.mkdir(parents=True)
        child.mkdir()
        track = album / "track.flac"
        track.write_bytes(self.fixture.read_bytes())
        source_before = {path.relative_to(source): path.read_bytes() for path in source.rglob("*") if path.is_file()}

        output = self.work / "managed-output"
        database_directory = self.work / "managed-db"
        database = database_directory / "catalog.sqlite"
        backup = database_directory / "backup.sqlite"
        config = self.work / "managed-config.json"
        parent_id, child_id = str(uuid.uuid4()), str(uuid.uuid4())
        settings = json.loads(self.config.read_text(encoding="utf-8"))
        settings.update(OutDirectory=str(output), Incremental=False,
                        Catalog={**settings.get("Catalog", {}), "DatabasePath": str(database)},
                        MediaDirectoryList=[{
                            "LibraryId": parent_id, "isActive": True,
                            "mediaPath": str(source), "mediaName": "Parent",
                        }])
        config.write_text(json.dumps(settings), encoding="utf-8")
        environment = self.config_environment()

        def worker_request(request_id, operation, parameters):
            payload = {"protocolVersion": 1, "requestId": request_id, "type": "run",
                       "operation": operation, "parameters": {"configPath": str(config), **parameters}}
            result = subprocess.run([str(ARGS.converter), "--worker"], input=json.dumps(payload) + "\n",
                                    capture_output=True, text=True, encoding="utf-8",
                                    env=environment, timeout=180)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            events = [json.loads(line) for line in result.stdout.splitlines()]
            completion = next((event for event in events
                               if event.get("type") == "completed" and event.get("requestId") == request_id), None)
            self.assertIsNotNone(completion, events)
            text = "".join(event.get("text", "") for event in events
                           if event.get("type") == "output" and event.get("requestId") == request_id)
            return events, completion, text

        scan_events, scanned, _ = worker_request("managed-scan", "catalog", {
            "inputPath": str(source), "profile": "standard", "fullRescan": True,
        })
        self.assertEqual(scanned["status"], "succeeded", scanned)
        ready = next(event for event in scan_events if event["type"] == "ready")
        self.assertIn("forgetCatalog", ready["capabilities"])
        self.assertIn("deleteCatalog", ready["capabilities"])
        self.assertIn("catalogs.maintenance.v1", ready["features"])

        settings["MediaDirectoryList"].append({
            "LibraryId": child_id, "isActive": True,
            "mediaPath": str(child), "mediaName": "Nested",
        })
        config.write_text(json.dumps(settings), encoding="utf-8")

        _, _, inventory_text = worker_request("managed-inventory", "listCatalogs", {})
        records = [json.loads(line) for line in inventory_text.splitlines() if line.startswith("{")]
        parent = next(record for record in records if record["libraryId"] == parent_id)
        self.assertEqual(parent["configuredState"], "enabled")
        self.assertEqual(parent["status"], "ready")

        _, stale_forget, _ = worker_request("managed-stale-forget", "forgetCatalog", {
            "libraryId": parent_id, "generation": str(parent["generation"] + 1),
        })
        self.assertEqual(stale_forget["status"], "failed", stale_forget)

        _, forgotten, _ = worker_request("managed-forget", "forgetCatalog", {
            "libraryId": parent_id, "generation": str(parent["generation"]),
        })
        self.assertEqual(forgotten["status"], "succeeded", forgotten)
        _, _, inventory_text = worker_request("managed-forgotten-inventory", "listCatalogs", {})
        records = [json.loads(line) for line in inventory_text.splitlines() if line.startswith("{")]
        parent = next(record for record in records if record["libraryId"] == parent_id)
        self.assertEqual((parent["status"], parent["lifecycleState"]), ("forgotten", "forgotten"))
        self.assertIn(child_id, {record["libraryId"] for record in records})

        conflict_events, conflict, conflict_text = worker_request("managed-overlap", "catalog", {
            "inputPath": str(child), "profile": "standard", "fullRescan": True,
        })
        self.assertEqual(conflict["status"], "failed", conflict_events)
        conflict_diagnostics = " ".join(
            item.get("message", "") for item in conflict.get("diagnostics", []))
        conflict_message = conflict_text + conflict_diagnostics
        self.assertIn("overlaps saved collection", conflict_message)
        self.assertIn("Parent", conflict_message)
        self.assertIn("enabled in Settings", conflict_message)
        self.assertIn("the selected folder is inside the saved one", conflict_message)

        _, deleted, delete_text = worker_request("managed-delete", "deleteCatalog", {
            "libraryId": parent_id, "generation": str(parent["generation"]), "backupPath": str(backup),
        })
        self.assertEqual(deleted["status"], "succeeded", deleted)
        self.assertTrue(backup.is_file(), delete_text)
        with closing(sqlite3.connect(backup)) as connection:
            self.assertEqual(connection.execute(
                "SELECT COUNT(*) FROM libraries WHERE library_uid=?", (parent_id,)).fetchone()[0], 1)
            self.assertGreater(connection.execute(
                "SELECT COUNT(*) FROM files WHERE library_id=(SELECT id FROM libraries WHERE library_uid=?)",
                (parent_id,)).fetchone()[0], 0)
        with closing(sqlite3.connect(database)) as connection:
            self.assertEqual(connection.execute(
                "SELECT COUNT(*) FROM libraries WHERE library_uid=?", (parent_id,)).fetchone()[0], 0)
            self.assertEqual(connection.execute("SELECT COUNT(*) FROM files").fetchone()[0], 0)
            self.assertEqual(connection.execute("SELECT COUNT(*) FROM albums").fetchone()[0], 0)

        _, nested_scan, nested_text = worker_request("managed-nested-scan", "catalog", {
            "inputPath": str(child), "profile": "standard", "fullRescan": True,
        })
        self.assertEqual(nested_scan["status"], "succeeded", nested_text)
        self.assertEqual(source_before, {
            path.relative_to(source): path.read_bytes() for path in source.rglob("*") if path.is_file()
        })

    def test_worker_catalog_rescan_summary_counts(self):
        source = self.work / "rescan-summary-library"
        for name in ("one", "two", "three", "four", "five", "six"):
            (source / name).mkdir(parents=True)
            (source / name / "track.flac").write_bytes(self.fixture.read_bytes())
        database = self.work / "rescan-summary-db" / "catalog.sqlite"
        config = self.work / "rescan-summary-config.json"
        library_id = str(uuid.uuid4())
        settings = json.loads(self.config.read_text(encoding="utf-8"))
        settings.update(OutDirectory=str(self.work / "rescan-summary-output"), Incremental=True,
                        Catalog={**settings.get("Catalog", {}), "DatabasePath": str(database)},
                        MediaDirectoryList=[{"LibraryId": library_id, "isActive": True,
                                             "mediaPath": str(source), "mediaName": "Summary"}])
        config.write_text(json.dumps(settings), encoding="utf-8")

        def scan(request_id, deep):
            payload = {"protocolVersion": 1, "requestId": request_id, "type": "run", "operation": "catalog",
                       "parameters": {"configPath": str(config), "inputPath": str(source),
                                      "profile": "standard", "fullRescan": deep}}
            result = subprocess.run([str(ARGS.converter), "--worker"], input=json.dumps(payload) + "\n",
                                    capture_output=True, text=True, encoding="utf-8",
                                    env=self.config_environment(), timeout=180)
            events = [json.loads(line) for line in result.stdout.splitlines()]
            ready = next(event for event in events if event["type"] == "ready")
            self.assertIn("catalog.rescan-summary.v1", ready["features"])
            completion = next(event for event in events
                              if event.get("requestId") == request_id and event["type"] == "completed")
            self.assertEqual(completion["status"], "succeeded", events)
            self.assertEqual(len(completion["catalogSummaries"]), 1, completion)
            summary = completion["catalogSummaries"][0]
            self.assertEqual(summary["libraryId"], library_id)
            return (summary["mode"], summary["reusedTracks"], summary["readTracks"], summary["removedFiles"])

        self.assertEqual(scan("first", False), ("quick", 0, 6, 0))
        self.assertEqual(scan("quick", False), ("quick", 6, 0, 0))
        self.assertEqual(scan("deep", True), ("deep", 0, 6, 0))
        # The test owns this generated fixture; deleting one file simulates a library change.
        (source / "three" / "track.flac").unlink()
        (source / "three").rmdir()
        self.assertEqual(scan("after-delete", False), ("quick", 5, 0, 1))

    def test_worker_database_maintenance_operations(self):
        source = self.work / "db-maintenance-library"
        kept_album, gone_album = source / "kept", source / "gone"
        kept_album.mkdir(parents=True)
        gone_album.mkdir()
        (kept_album / "track.flac").write_bytes(self.fixture.read_bytes())
        gone_track = gone_album / "track.flac"
        gone_track.write_bytes(self.fixture.read_bytes())

        output = self.work / "db-maintenance-output"
        database_directory = self.work / "db-maintenance-db"
        database = database_directory / "catalog.sqlite"
        config = self.work / "db-maintenance-config.json"
        library_id = str(uuid.uuid4())
        settings = json.loads(self.config.read_text(encoding="utf-8"))
        settings.update(OutDirectory=str(output), Incremental=False,
                        Catalog={**settings.get("Catalog", {}), "DatabasePath": str(database)},
                        MediaDirectoryList=[{
                            "LibraryId": library_id, "isActive": True,
                            "mediaPath": str(source), "mediaName": "Maintained",
                        }])
        config.write_text(json.dumps(settings), encoding="utf-8")
        environment = self.config_environment()

        def worker_request(request_id, operation, parameters, request_type="run"):
            payload = {"protocolVersion": 1, "requestId": request_id, "type": request_type,
                       "operation": operation, "parameters": {"configPath": str(config), **parameters}}
            result = subprocess.run([str(ARGS.converter), "--worker"], input=json.dumps(payload) + "\n",
                                    capture_output=True, text=True, encoding="utf-8",
                                    env=environment, timeout=180)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            events = [json.loads(line) for line in result.stdout.splitlines()]
            completion = next((event for event in events if event.get("requestId") == request_id and
                               event.get("type") in ("completed", "error")), None)
            self.assertIsNotNone(completion, events)
            text = "".join(event.get("text", "") for event in events
                           if event.get("type") == "output" and event.get("requestId") == request_id)
            records = [json.loads(line) for line in text.splitlines() if line.startswith("{")]
            return events, completion, records

        def generation():
            _, _, records = worker_request("db-inventory", "listCatalogs", {})
            return str(next(r for r in records if r["libraryId"] == library_id)["generation"])

        def library_counts(path):
            with closing(sqlite3.connect(path)) as connection:
                return connection.execute(
                    "SELECT (SELECT COUNT(*) FROM files), (SELECT COUNT(*) FROM albums), "
                    "(SELECT COUNT(*) FROM catalog_runs)").fetchone()

        _, fresh_info, fresh_records = worker_request("db-info-fresh", "databaseInfo", {})
        self.assertEqual(fresh_info["status"], "succeeded", fresh_info)
        self.assertEqual((fresh_records[0]["exists"], fresh_records[0]["currentFiles"]), (False, 0))
        _, fresh_stats, fresh_stats_records = worker_request("db-stats-fresh", "catalogStatistics", {})
        self.assertEqual((fresh_stats["status"], fresh_stats_records[0]["files"]), ("succeeded", 0))
        _, fresh_check, fresh_check_text = worker_request("db-check-fresh", "checkDatabase", {})
        self.assertEqual(fresh_check["status"], "failed", fresh_check)
        self.assertFalse(database.exists())

        events, scanned, _ = worker_request("db-scan", "catalog", {
            "inputPath": str(source), "profile": "standard", "fullRescan": True})
        self.assertEqual(scanned["status"], "succeeded", events)
        ready = next(event for event in events if event["type"] == "ready")
        self.assertIn("database.maintenance.v1", ready["features"])
        for capability in ("databaseInfo", "checkDatabase", "backupDatabase", "catalogStatistics", "missingFiles",
                           "optimizeDatabase", "relocateCatalog", "pruneCatalog", "restoreDatabase"):
            self.assertIn(capability, ready["capabilities"])

        _, info, info_records = worker_request("db-info", "databaseInfo", {})
        self.assertEqual(info["status"], "succeeded", info)
        self.assertEqual(info_records[0]["type"], "databaseInfo")
        self.assertTrue(info_records[0]["exists"])
        self.assertEqual((info_records[0]["activeCollections"], info_records[0]["currentFiles"]), (1, 2))
        _, checked, check_records = worker_request("db-check", "checkDatabase", {})
        self.assertEqual((checked["status"], check_records[0]["ok"]), ("succeeded", True))
        _, stats, stats_records = worker_request("db-stats", "catalogStatistics", {"libraryIds": [library_id]})
        self.assertEqual(stats["status"], "succeeded", stats)
        self.assertEqual((stats_records[0]["albums"], stats_records[0]["files"]), (2, 2))
        self.assertEqual(stats_records[0]["formats"].get("flac"), 2, stats_records)

        unsafe_backup = source / "backup.sqlite"
        _, unsafe, _ = worker_request("db-unsafe-backup", "backupDatabase", {"backupPath": str(unsafe_backup)})
        self.assertEqual(unsafe["status"], "failed", unsafe)
        self.assertFalse(unsafe_backup.exists())
        first_backup = database_directory / "first-backup.sqlite"
        _, backed_up, _ = worker_request("db-backup", "backupDatabase", {"backupPath": str(first_backup)})
        self.assertEqual(backed_up["status"], "succeeded", backed_up)
        self.assertEqual(library_counts(first_backup), library_counts(database))

        # The test owns this generated fixture; removing a file simulates a library change outside the toolkit.
        gone_track.unlink()
        gone_album.rmdir()
        _, missing, missing_records = worker_request("db-missing", "missingFiles", {})
        self.assertEqual(missing["status"], "succeeded", missing)
        self.assertEqual((missing_records[0]["rootAvailable"], missing_records[0]["missing"]), (True, 1))
        self.assertEqual(missing_records[0]["missingPaths"], ["gone/track.flac"])

        _, rescanned, _ = worker_request("db-rescan", "catalog", {
            "inputPath": str(source), "profile": "standard", "fullRescan": True, "allowMassRemoval": True})
        self.assertEqual(rescanned["status"], "succeeded", rescanned)
        before_prune = library_counts(database)
        _, no_backup, _ = worker_request("db-prune-no-backup", "pruneCatalog", {
            "libraryId": library_id, "generation": generation()})
        self.assertEqual(no_backup.get("type"), "error", no_backup)
        _, previewed, preview_records = worker_request("db-prune-preview", "pruneCatalog", {
            "libraryId": library_id, "generation": generation()}, "preview")
        self.assertEqual(previewed["status"], "succeeded", previewed)
        self.assertEqual((preview_records[0]["preview"], preview_records[0]["files"]), (True, 1))
        self.assertEqual(library_counts(database), before_prune)
        prune_backup = database_directory / "prune-backup.sqlite"
        _, pruned, prune_records = worker_request("db-prune", "pruneCatalog", {
            "libraryId": library_id, "generation": generation(), "backupPath": str(prune_backup)})
        self.assertEqual(pruned["status"], "succeeded", pruned)
        self.assertEqual(library_counts(prune_backup), before_prune)
        after_prune = library_counts(database)
        self.assertEqual(after_prune[0], before_prune[0] - 1)
        self.assertEqual(after_prune[1], before_prune[1] - 1)
        self.assertEqual(prune_records[0]["runs"], 0)
        _, third_scan, _ = worker_request("db-third-scan", "catalog", {
            "inputPath": str(source), "profile": "standard", "fullRescan": True})
        self.assertEqual(third_scan["status"], "succeeded", third_scan)
        _, runs_pruned, runs_records = worker_request("db-prune-runs", "pruneCatalog", {
            "libraryId": library_id, "generation": generation(),
            "backupPath": str(database_directory / "prune-runs-backup.sqlite")})
        self.assertEqual(runs_pruned["status"], "succeeded", runs_pruned)
        self.assertEqual((runs_records[0]["files"], runs_records[0]["runs"]), (0, 1))
        after_prune = library_counts(database)

        moved = self.work / "db-maintenance-moved"
        shutil.copytree(source, moved)
        other_root = self.work / "db-maintenance-other"
        other_root.mkdir()
        settings["MediaDirectoryList"].append({"LibraryId": str(uuid.uuid4()), "isActive": True,
                                               "mediaPath": str(other_root), "mediaName": "Other"})
        config.write_text(json.dumps(settings), encoding="utf-8")
        before_overlap = (generation(), library_counts(database))
        _, overlapping, _ = worker_request("db-relocate-overlap", "relocateCatalog", {
            "libraryId": library_id, "generation": before_overlap[0], "newRoot": str(other_root / "inner")})
        self.assertEqual(overlapping["status"], "failed", overlapping)
        self.assertEqual((generation(), library_counts(database)), before_overlap)
        settings["MediaDirectoryList"].pop()
        config.write_text(json.dumps(settings), encoding="utf-8")
        _, relocated, relocate_records = worker_request("db-relocate", "relocateCatalog", {
            "libraryId": library_id, "generation": generation(), "newRoot": str(moved)})
        self.assertEqual(relocated["status"], "succeeded", relocated)
        self.assertEqual(Path(relocate_records[0]["sourcePath"]).resolve(), moved.resolve())
        settings["MediaDirectoryList"][0]["mediaPath"] = str(moved)
        config.write_text(json.dumps(settings), encoding="utf-8")

        _, optimized, optimize_records = worker_request("db-optimize", "optimizeDatabase", {})
        self.assertEqual(optimized["status"], "succeeded", optimized)
        self.assertIn("bytesAfter", optimize_records[0])

        restore_backup = database_directory / "restore-safety.sqlite"
        _, restored, _ = worker_request("db-restore", "restoreDatabase", {
            "restorePath": str(first_backup), "backupPath": str(restore_backup)})
        self.assertEqual(restored["status"], "succeeded", restored)
        self.assertEqual(library_counts(restore_backup)[:2], after_prune[:2])
        self.assertEqual(library_counts(database), library_counts(first_backup))
        self.assertFalse(Path(str(database) + "-wal").exists() and Path(str(database) + "-wal").stat().st_size)
        _, rechecked, _ = worker_request("db-recheck", "checkDatabase", {})
        self.assertEqual(rechecked["status"], "succeeded", rechecked)
        self.assertEqual(sorted(p.name for p in database_directory.iterdir() if p.name.endswith(".tmp")), [])

    def test_catalog_csv_export_preserves_tags_provenance_and_refuses_overwrite(self):
        source = self.work / "csv-source"
        track = source / "Album 音" / "track.flac"
        track.parent.mkdir(parents=True)
        track_bytes = replace_vorbis_comment_blocks(self.fixture.read_bytes(), [
            vorbis_comment_payload("Generated fixture", [
                b"TITLE==1+1", "ARTIST=Artist, \u97f3".encode("utf-8"), b"ARTIST=Second artist",
            ])
        ])
        track.write_bytes(track_bytes)
        output = self.work / "csv-output"
        library_id = str(uuid.uuid4())
        settings = json.loads(self.config.read_text(encoding="utf-8"))
        settings.update(OutDirectory=str(output), MediaDirectoryList=[{
            "LibraryId": library_id, "isActive": True,
            "mediaPath": str(source), "mediaName": "CSV Library",
        }])
        config = self.work / "csv-config.json"
        config.write_text(json.dumps(settings), encoding="utf-8")
        cataloged = run(ARGS.converter, "catalog", library_id, "--output-dir", output,
                        "--config", config, env=self.config_environment())
        self.assertEqual(cataloged.returncode, 0, cataloged.stdout + cataloged.stderr)

        preview_payload = {"protocolVersion": 1, "requestId": "csv-export-preview",
                           "type": "preview", "operation": "exportCatalogCsv",
                           "parameters": {"libraryIds": [library_id], "outputDirectory": str(output),
                                          "format": "json", "fields": ["technical", "normalizedTags"],
                                          "audioFormat": "FLAC", "configPath": str(config)}}
        preview_result = subprocess.run([str(ARGS.converter), "--worker"],
                                        input=json.dumps(preview_payload) + "\n",
                                        capture_output=True, text=True, encoding="utf-8",
                                        env=self.config_environment(), timeout=180)
        self.assertEqual(preview_result.returncode, 0, preview_result.stderr)
        preview_events = [json.loads(line) for line in preview_result.stdout.splitlines()]
        preview_output = next(event["text"] for event in preview_events
                              if event.get("type") == "output" and event.get("stream") == "stdout")
        export_preview = json.loads(preview_output)
        self.assertEqual(export_preview["matchingTrackCount"], 1)
        self.assertEqual(export_preview["scannedTrackCount"], 1)
        self.assertEqual(export_preview["sampleTracks"][0]["record"]["file"]["relativePath"],
                         "Album 音/track.flac")
        self.assertFalse((output / "catalog-export").exists(),
                         "Preview must not create output folders or files")
        cli_preview = run(
            ARGS.converter, "catalog-export", "--library-id", library_id,
            "--format", "json", "--include", "technical", "--include", "findings",
            "--audio-format", "FLAC", "--preview", "--config", config,
            env=self.config_environment(),
        )
        self.assertEqual(cli_preview.returncode, 0, cli_preview.stdout + cli_preview.stderr)
        try:
            cli_preview_json = json.loads(cli_preview.stdout)
        except json.JSONDecodeError as error:
            self.fail(f"CLI export preview was not JSON: {cli_preview.stdout!r}; {error}")
        self.assertEqual(cli_preview_json["matchingTrackCount"], 1)

        no_match_payload = {**preview_payload, "requestId": "csv-export-filter-preview",
                            "parameters": {**preview_payload["parameters"],
                                           "findingCodes": ["NOT_A_REAL_FINDING"]}}
        no_match_result = subprocess.run([str(ARGS.converter), "--worker"],
                                         input=json.dumps(no_match_payload) + "\n",
                                         capture_output=True, text=True, encoding="utf-8",
                                         env=self.config_environment(), timeout=180)
        self.assertEqual(no_match_result.returncode, 0, no_match_result.stderr)
        no_match_events = [json.loads(line) for line in no_match_result.stdout.splitlines()]
        no_match_output = next(event["text"] for event in no_match_events
                               if event.get("type") == "output" and event.get("stream") == "stdout")
        self.assertEqual(json.loads(no_match_output)["matchingTrackCount"], 0)

        payload = {"protocolVersion": 1, "requestId": "csv-export", "type": "run",
                   "operation": "exportCatalogCsv",
                   "parameters": {"libraryIds": [library_id], "outputDirectory": str(output),
                                  "configPath": str(config)}}
        result = subprocess.run([str(ARGS.converter), "--worker"], input=json.dumps(payload) + "\n",
                                capture_output=True, text=True, encoding="utf-8",
                                env=self.config_environment(), timeout=180)
        self.assertEqual(result.returncode, 0, result.stderr)
        events = [json.loads(line) for line in result.stdout.splitlines()]
        completed = next(event for event in events
                         if event.get("type") == "completed" and event.get("requestId") == "csv-export")
        self.assertEqual(completed["status"], "succeeded", events)
        ready = next(event for event in events if event["type"] == "ready")
        self.assertIn("exportCatalogCsv", ready["capabilities"])
        self.assertIn("catalog.csv-export.v1", ready["features"])
        self.assertIn("catalog.export-options.v1", ready["features"])

        export = output / "catalog-export"
        manifest = json.loads((export / "manifest.json").read_text(encoding="utf-8"))
        self.assertEqual(manifest["snapshotKind"], "committed-sqlite-catalog")
        self.assertEqual(manifest["trackCount"], 1)
        self.assertEqual(manifest["libraries"][0]["libraryId"], library_id)
        self.assertGreaterEqual(manifest["libraries"][0]["generation"], 1)
        with (export / "tracks.csv").open(encoding="utf-8", newline="") as stream:
            track_rows = list(csv.DictReader(stream))
        self.assertEqual(len(track_rows), 1)
        self.assertEqual(track_rows[0]["relative_path"], "Album 音/track.flac")
        with (export / "tags.csv").open(encoding="utf-8", newline="") as stream:
            tag_rows = list(csv.DictReader(stream))
        artists = [row["value"] for row in tag_rows if row["key"] == "artists"]
        self.assertEqual(artists, ["Artist, 音", "Second artist"])
        self.assertIn("'=1+1", [row["value"] for row in tag_rows if row["key"] == "title"])

        original_tracks = (export / "tracks.csv").read_bytes()
        refused = run(ARGS.converter, "catalog-export", "--library-id", library_id,
                      "--output-dir", output, "--config", config,
                      env=self.config_environment())
        self.assertNotEqual(refused.returncode, 0, refused.stdout + refused.stderr)
        self.assertEqual((export / "tracks.csv").read_bytes(), original_tracks)
        self.assertEqual(track.read_bytes(), track_bytes)

        json_output = self.work / "json-catalog-output"
        json_payload = {"protocolVersion": 1, "requestId": "json-catalog-export", "type": "run",
                        "operation": "exportCatalogCsv",
                        "parameters": {"libraryIds": [library_id], "outputDirectory": str(json_output),
                                       "format": "json", "fields": ["technical", "rawTags"],
                                       "configPath": str(config)}}
        json_result = subprocess.run([str(ARGS.converter), "--worker"],
                                     input=json.dumps(json_payload) + "\n",
                                     capture_output=True, text=True, encoding="utf-8",
                                     env=self.config_environment(), timeout=180)
        self.assertEqual(json_result.returncode, 0, json_result.stderr)
        json_events = [json.loads(line) for line in json_result.stdout.splitlines()]
        json_completed = next(event for event in json_events
                              if event.get("type") == "completed" and
                              event.get("requestId") == "json-catalog-export")
        self.assertEqual(json_completed["status"], "succeeded", json_events)
        catalog_json = json.loads(
            (json_output / "catalog-export" / "catalog.json").read_text(encoding="utf-8"))
        self.assertEqual(catalog_json["tracks"][0]["record"]["file"]["relativePath"],
                         "Album 音/track.flac")
        self.assertIn("technical", catalog_json["tracks"][0]["record"])
        self.assertIn("rawTags", catalog_json["tracks"][0]["record"])
        self.assertNotIn("tags", catalog_json["tracks"][0]["record"])

    def test_track_duplicate_report_uses_stored_hashes_only(self):
        source = self.work / "track-duplicate-source"
        audio = self.fixture.read_bytes()
        copies = {
            "Album A/one.flac": audio,
            "Album A/two.flac": audio,
            "Album B/three.flac": audio,
            "Album C/tag-variant.flac": replace_vorbis_comment_blocks(audio, [
                vorbis_comment_payload("Generated fixture", [b"TITLE=Tag-only variant"]),
            ]),
        }
        for relative, content in copies.items():
            path = source / relative
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(content)
        source_before = {path.relative_to(source): path.read_bytes() for path in source.rglob("*")
                         if path.is_file()}
        output = self.work / "track-duplicate-output"
        library_id = str(uuid.uuid4())
        settings = json.loads(self.config.read_text(encoding="utf-8"))
        settings.update(OutDirectory=str(output), MediaDirectoryList=[{
            "LibraryId": library_id, "isActive": True,
            "mediaPath": str(source), "mediaName": "Track duplicates",
        }])
        config = self.work / "track-duplicates-config.json"
        config.write_text(json.dumps(settings), encoding="utf-8")
        cataloged = run(ARGS.converter, "catalog", library_id, "--output-dir", output,
                        "--config", config, env=self.config_environment())
        self.assertEqual(cataloged.returncode, 0, cataloged.stdout + cataloged.stderr)

        missing_report = self.work / "track-duplicates-missing.json"
        reserved_old_temp = Path(str(missing_report) + ".partial")
        reserved_old_temp.write_text("must remain untouched", encoding="utf-8")
        missing = run(ARGS.converter, "track-duplicates", "--library-id", library_id,
                      "--report", missing_report, "--config", config,
                      env=self.config_environment())
        self.assertEqual(missing.returncode, 0, missing.stdout + missing.stderr)
        self.assertEqual(reserved_old_temp.read_text(encoding="utf-8"), "must remain untouched")
        missing_data = json.loads(missing_report.read_text(encoding="utf-8"))
        self.assertEqual(missing_data["libraries"][0]["tracksWithInsufficientEvidence"], 4)
        self.assertEqual(missing_data["groups"], [])

        verified = run(ARGS.converter, "catalog", library_id, "--profile", "verify",
                       "--full-rescan", "--output-dir", output, "--config", config,
                       env=self.config_environment())
        self.assertEqual(verified.returncode, 0, verified.stdout + verified.stderr)
        report = self.work / "track-duplicates-verified.json"
        payload = {"protocolVersion": 1, "requestId": "track-duplicates", "type": "run",
                   "operation": "trackDuplicates",
                   "parameters": {"libraryIds": [library_id], "reportPath": str(report),
                                  "configPath": str(config)}}
        offline_source = source.with_name("track-duplicate-source-offline")
        source.rename(offline_source)
        try:
            result = subprocess.run([str(ARGS.converter), "--worker"], input=json.dumps(payload) + "\n",
                                    capture_output=True, text=True, encoding="utf-8",
                                    env=self.config_environment(), timeout=180)
        finally:
            offline_source.rename(source)
        self.assertEqual(result.returncode, 0, result.stderr)
        events = [json.loads(line) for line in result.stdout.splitlines()]
        completed = next(event for event in events
                         if event.get("type") == "completed" and event.get("requestId") == "track-duplicates")
        self.assertEqual(completed["status"], "succeeded", events)
        ready = next(event for event in events if event["type"] == "ready")
        self.assertIn("trackDuplicates", ready["capabilities"])
        self.assertIn("duplicates.tracks.v1", ready["features"])

        data = json.loads(report.read_text(encoding="utf-8"))
        self.assertEqual(data["libraries"][0]["tracksWithInsufficientEvidence"], 0)
        byte_groups = [group for group in data["groups"] if group["equality"] == "byte-identical"]
        pcm_groups = [group for group in data["groups"] if group["equality"] == "decoded-pcm-identical"]
        self.assertTrue(any(group["scope"] == "within-album" for group in byte_groups), data)
        self.assertTrue(any(group["scope"] == "across-albums" for group in byte_groups), data)
        pcm_across = next(group for group in pcm_groups
                          if group["scope"] == "across-albums" and len(group["files"]) == 4)
        self.assertGreater(len({item["fileSha256"] for item in pcm_across["files"]}), 1, pcm_across)
        self.assertTrue(all(item.get("pcmSha256") for item in pcm_across["files"]), pcm_across)
        self.assertEqual(source_before, {path.relative_to(source): path.read_bytes()
                                         for path in source.rglob("*") if path.is_file()})

    def test_worker_ignores_prototype_catalog_folders_without_deleting_exports(self):
        output = self.work / "resolve-output"
        config = self.work / "resolve-config.json"
        configured = self.work / "music-a"
        retired = self.work / "music-old"
        for source in (configured, retired):
            album = source / "album"
            album.mkdir(parents=True)
            (album / "track.flac").write_bytes(self.fixture.read_bytes())
        source_before = {path: path.read_bytes() for source in (configured, retired)
                         for path in source.rglob("*") if path.is_file()}
        settings = json.loads(self.config.read_text(encoding="utf-8"))
        settings.update(OutDirectory=str(output), MediaDirectoryList=[
            {"LibraryId": "c0a80123-4567-489a-bcde-123456789abc",
             "isActive": True, "mediaPath": str(configured), "mediaName": "Rock"}])
        config.write_text(json.dumps(settings), encoding="utf-8")
        catalog_root = output / "catalog-json"
        configured_export = catalog_root / "Rock"
        configured_export.mkdir(parents=True)
        (configured_export / "media_out_rock_1.json").write_text("[]", encoding="utf-8")
        retired_export = catalog_root / "retired"
        retired_export.mkdir()
        (retired_export / "media_out_retired_1.json").write_text("[]", encoding="utf-8")
        foreign = catalog_root / "foreign"
        foreign.mkdir()
        (foreign / "media_out_foreign_1.json").write_text("[]", encoding="utf-8")
        (foreign / "notes.txt").write_text("user file", encoding="utf-8")

        def worker_request(request_id, operation, parameters):
            payload = {"protocolVersion": 1, "requestId": request_id, "type": "run",
                       "operation": operation, "parameters": parameters}
            result = subprocess.run([str(ARGS.converter), "--worker"], input=json.dumps(payload) + "\n",
                                    capture_output=True, text=True, encoding="utf-8",
                                    env=self.config_environment(), timeout=180)
            self.assertEqual(result.returncode, 0, result.stderr)
            events = [json.loads(line) for line in result.stdout.splitlines()]
            text = "".join(event.get("text", "") for event in events
                           if event.get("type") == "output" and event.get("requestId") == request_id)
            return events, [json.loads(line) for line in text.splitlines() if line.startswith("{")]

        common = {"outputDirectory": str(output), "configPath": str(config)}
        events, records = worker_request("inventory", "listCatalogs", common)
        ready = next(event for event in events if event["type"] == "ready")
        self.assertNotIn("removeCatalog", ready["capabilities"])
        self.assertNotIn("catalogs.remove.v1", ready["features"])
        [entry] = records
        self.assertEqual((entry["name"], entry["status"], entry["libraryId"]),
                         ("Rock", "not-scanned", settings["MediaDirectoryList"][0]["LibraryId"]))
        self.assertNotEqual(Path(entry["catalogPath"]).parent, catalog_root)
        events, records = worker_request("reject-shared", "listCatalogs", {**common, "shared": False})
        self.assertTrue(any(event["type"] == "error" and "always reads SQLite" in event["message"]
                            for event in events), events)
        self.assertEqual(records, [])

        exports_before = {path.relative_to(catalog_root): path.read_bytes()
                          for path in catalog_root.rglob("*") if path.is_file()}
        events, records = worker_request("reject-remove", "removeCatalog",
                                         {**common, "catalogPath": str(catalog_root / "music-old")})
        error = next(event for event in events
                     if event["type"] == "error" and event.get("requestId") == "reject-remove")
        self.assertIn("Unsupported operation: removeCatalog", error["message"])
        self.assertEqual(records, [])
        self.assertEqual(exports_before, {path.relative_to(catalog_root): path.read_bytes()
                                          for path in catalog_root.rglob("*") if path.is_file()})
        self.assertEqual(source_before, {path: path.read_bytes() for source in (configured, retired)
                                         for path in source.rglob("*") if path.is_file()})

    def test_worker_quarantines_only_explicitly_selected_duplicate_album(self):
        worker_source = self.work / "source-library"
        worker_source.mkdir()
        albums = [worker_source / "first", worker_source / "second"]
        worker_output = self.work / "worker-output"
        for album in albums:
            album.mkdir()
            (album / "track.flac").write_bytes(self.fixture.read_bytes())
            (album / "cover.jpg").write_bytes(self.image)
            (album / "booklet").mkdir()

        def source_snapshot():
            return {path.relative_to(worker_source): (path.is_dir(), path.stat().st_mtime_ns,
                                                     None if path.is_dir() else path.read_bytes())
                    for path in worker_source.rglob("*")}

        source_before = source_snapshot()
        settings = json.loads(self.config.read_text(encoding="utf-8"))
        settings["OutDirectory"] = str(worker_output)
        settings["MediaDirectoryList"] = [
            {"LibraryId": "c0a80123-4567-489a-bcde-123456789abc",
             "isActive": True, "mediaPath": str(worker_source), "mediaName": "source-library"}]
        config = self.work / "duplicate-review-config.json"
        config.write_text(json.dumps(settings), encoding="utf-8")
        library_id = settings["MediaDirectoryList"][0]["LibraryId"]
        scanned = run(ARGS.converter, "catalog", worker_source, "--output-dir", worker_output,
                      "--config", config, "--profile", "verify", "--store", "json")
        self.assertEqual(scanned.returncode, 0, scanned.stdout + scanned.stderr)
        report_path = self.work / "duplicate-review.json"
        # Added after scan: nested inspection must not depend on catalog presence or change match evidence.
        for index, album in enumerate(albums):
            (album / "booklet" / "art").mkdir()
            (album / "booklet" / "art" / "back.jpg").write_bytes(self.image + bytes([index]))
            (album / "CD2").mkdir()
            (album / "CD2" / "bonus.flac").write_bytes(self.fixture.read_bytes())
        (albums[1] / "CD2" / "extra.flac").write_bytes(self.fixture.read_bytes())
        source_before = source_snapshot()
        environment = self.job_environment()

        def worker_request(request_id, parameters, *, env=environment):
            request = {
                "protocolVersion": 1,
                "requestId": request_id,
                "type": "run",
                "operation": "duplicates",
                "parameters": parameters,
            }
            return subprocess.run(
                [str(ARGS.converter), "--worker"],
                input=json.dumps(request, ensure_ascii=False) + "\n",
                capture_output=True, text=True, encoding="utf-8", env=env, timeout=120)

        report_result = worker_request("duplicate-report", {
            "libraryIds": [library_id],
            "reportPath": str(report_path),
            "configPath": str(config),
        })
        self.assertEqual(report_result.returncode, 0, report_result.stdout + report_result.stderr)
        report_events = [json.loads(line) for line in report_result.stdout.splitlines()]
        report_completed = next(event for event in report_events if event.get("requestId") == "duplicate-report"
                                and event["type"] == "completed")
        self.assertEqual(report_completed["status"], "succeeded",
                         (report_events, report_result.stdout, report_result.stderr))
        report = json.loads(report_path.read_text(encoding="utf-8"))
        self.assertEqual(len(report["groups"]), 1)
        details = report["groups"][0]["albumDetails"]
        self.assertEqual({item["albumPath"] for item in details}, {str(album) for album in albums})
        for item in details:
            track = item["tracks"][0]
            self.assertEqual(track["name"], "track.flac")
            self.assertEqual(track["status"], "readable")
            self.assertEqual(track["current"]["audio"]["codec"], "flac")
            self.assertTrue(track["current"]["tags"])
            self.assertEqual(track["scan"]["schemaVersion"], 2)
            entries = {entry["name"]: entry for entry in item["entries"]}
            self.assertTrue(item["recursive"])
            self.assertEqual(entries["cover.jpg"]["sizeBytes"], len(self.image))
            self.assertEqual(entries["cover.jpg"]["sha256"], hashlib.sha256(self.image).hexdigest())
            self.assertEqual(entries["booklet"]["kind"], "directory")
            self.assertIsNone(entries["booklet"]["sizeBytes"])
            nested_art = str(Path("booklet") / "art" / "back.jpg")
            self.assertIn(nested_art, entries)
            self.assertEqual(entries[nested_art]["sha256"], hashlib.sha256(
                (Path(item["albumPath"]) / nested_art).read_bytes()).hexdigest())
            bonus = next(track for track in item["nestedTracks"]
                         if track["name"] == str(Path("CD2") / "bonus.flac"))
            self.assertEqual(bonus["current"]["audio"]["codec"], "flac")
            self.assertTrue(bonus["current"]["tags"])
            self.assertIsNone(bonus["scan"])
            self.assertEqual(item["currentTrackCount"], 1)
            self.assertEqual(len(item["tracks"]), 1)
        self.assertNotEqual(details[0]["entries"], details[1]["entries"])
        self.assertEqual(source_snapshot(), source_before, "Comparison report changed the source library")
        broken_track = albums[0] / "CD2" / "unreadable.flac"
        broken_track.write_bytes(b"not audio")
        try:
            broken_before = source_snapshot()
            failed_result = worker_request("duplicate-nested-failure", {
                "libraryIds": [library_id],
                "reportPath": str(self.work / "duplicate-nested-failure.json"),
                "configPath": str(config),
            })
            failed_events = [json.loads(line) for line in failed_result.stdout.splitlines()]
            failed_completed = next(event for event in failed_events
                                    if event.get("requestId") == "duplicate-nested-failure"
                                    and event["type"] == "completed")
            self.assertEqual(failed_completed["status"], "failed", failed_result.stdout)
            self.assertIn("unreadable.flac", failed_result.stdout + failed_result.stderr)
            self.assertEqual(source_snapshot(), broken_before, "Failed recursive inspection changed source files")
        finally:
            broken_track.unlink()
        # Removing the generated broken fixture changes only its parent timestamp.
        source_before = source_snapshot()
        selected_album = report["groups"][0]["albums"][0]

        unsafe_state = worker_source / "unsafe-job-state"
        unsafe = worker_request("duplicate-unsafe-state", {
            "libraryIds": [library_id], "outputDirectory": str(worker_output),
            "configPath": str(config), "duplicateQuarantinePaths": [selected_album],
        }, env={**environment, "AUDIOLIBRARYTOOLKIT_STATE_DIR": str(unsafe_state)})
        self.assertIn("reservation registry overlaps a source library", unsafe.stdout + unsafe.stderr)
        self.assertFalse(unsafe_state.exists())
        self.assertFalse((worker_output / "quarantine").exists())

        paused = run(ARGS.converter, "catalog", worker_source, "--output-dir", worker_output,
                     "--config", config, "--profile", "verify", env={
                         **environment, "AUDIOLIBRARYTOOLKIT_TEST_PAUSE_AFTER_DISCOVERY": "1",
                     })
        self.assertEqual(paused.returncode, 3, paused.stdout + paused.stderr)
        [catalog_job] = self.job_records(environment)
        read_only = worker_request("duplicate-read-while-reserved", {
            "libraryIds": [library_id], "configPath": str(config),
        })
        self.assertTrue(any(event.get("type") == "completed" and event.get("status") == "succeeded"
                            for event in map(json.loads, read_only.stdout.splitlines())), read_only.stdout)
        reserved = worker_request("duplicate-reserved", {
            "libraryIds": [library_id], "outputDirectory": str(worker_output),
            "configPath": str(config), "duplicateQuarantinePaths": [selected_album],
        })
        reserved_events = [json.loads(line) for line in reserved.stdout.splitlines()]
        completion = next(event for event in reserved_events if event.get("requestId") == "duplicate-reserved"
                          and event["type"] == "completed")
        self.assertEqual(completion["status"], "failed", reserved_events)
        self.assertIn(f"reserved by job {catalog_job['jobId']}", reserved.stdout + reserved.stderr)
        self.assertFalse((worker_output / "quarantine").exists())
        released = run(ARGS.converter, "jobs", "dismiss", catalog_job["jobId"], env=environment)
        self.assertEqual(released.returncode, 0, released.stdout + released.stderr)

        added_track = albums[1] / "added-after-scan.flac"
        added_track.write_bytes(self.fixture.read_bytes())
        try:
            changed_before = source_snapshot()
            refused = worker_request("duplicate-stale-selection", {
                "libraryIds": [library_id], "outputDirectory": str(worker_output),
                "configPath": str(config), "duplicateQuarantinePaths": [selected_album],
            })
            refusal_events = [json.loads(line) for line in refused.stdout.splitlines()]
            completion = next(event for event in refusal_events
                              if event.get("requestId") == "duplicate-stale-selection"
                              and event["type"] == "completed")
            self.assertEqual(completion["status"], "failed", refusal_events)
            self.assertFalse((worker_output / "quarantine").exists())
            self.assertEqual(source_snapshot(), changed_before)
        finally:
            added_track.unlink()
        source_before = source_snapshot()

        quarantine_result = worker_request("duplicate-quarantine", {
            "libraryIds": [library_id],
            "outputDirectory": str(worker_output),
            "configPath": str(config),
            "duplicateQuarantinePaths": [selected_album],
        })
        self.assertEqual(quarantine_result.returncode, 0, quarantine_result.stdout + quarantine_result.stderr)
        quarantine_events = [json.loads(line) for line in quarantine_result.stdout.splitlines()]
        quarantine_completed = next(event for event in quarantine_events
                                    if event.get("requestId") == "duplicate-quarantine" and
                                    event["type"] == "completed")
        self.assertEqual(quarantine_completed["status"], "succeeded", quarantine_events)
        self.assertEqual(source_snapshot(), source_before, "Duplicate quarantine changed the source library")
        receipts = list((worker_output / "quarantine").rglob("move.json"))
        self.assertEqual(len(receipts), 1)
        self.assertEqual(json.loads(receipts[0].read_text(encoding="utf-8"))["state"], "completed")
        copied = receipts[0].parent / Path(selected_album).name / "track.flac"
        self.assertEqual(copied.read_bytes(), (Path(selected_album) / "track.flac").read_bytes())

        legacy_move_result = worker_request("duplicate-move", {
            "libraryIds": [library_id],
            "outputDirectory": str(worker_output),
            "configPath": str(config),
            "duplicateQuarantinePaths": [selected_album],
            "duplicateSelectionAction": "move",
        })
        legacy_events = [json.loads(line) for line in legacy_move_result.stdout.splitlines()]
        legacy_error = next(event for event in legacy_events
                            if event.get("requestId") == "duplicate-move" and event["type"] == "error")
        self.assertIn("copy-only", legacy_error["message"])
        self.assertEqual(source_snapshot(), source_before, "Rejected legacy move request changed the source")
        self.assertFalse((worker_output / "removed-duplicates").exists())

    def test_scan_ffmpeg_warnings_are_file_only_and_preserved_in_report(self):
        self.track.unlink()
        template = self.work / "duration-warning.mp3"
        checked(ARGS.ffmpeg, "-v", "error", "-f", "lavfi", "-i",
                "sine=frequency=997:sample_rate=44100:duration=0.4",
                "-c:a", "libmp3lame", "-b:a", "128k", "-write_xing", "0", template)
        tracks = [self.source / f"audio-\u97f3-{index}.mp3" for index in range(20)]
        for track in tracks:
            track.write_bytes(template.read_bytes())
        original = {path: path.read_bytes() for path in tracks}
        env = self.config_environment()
        env["XDG_STATE_HOME"] = str(self.work / "state-home")
        for mode in ("menu", "cli"):
            with self.subTest(mode=mode):
                if mode == "menu":
                    library = {"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}
                    result = self.legacy([library],
                        "2\n\nRUN\n", env=env, LogLevel=2, MetadataScanMaxThreads=4)
                    [report_path] = self.catalog_artifacts(library, "catalog-reports").glob("*/scan-report.json")
                else:
                    result = run(ARGS.converter, "catalog", library["LibraryId"], "--full-rescan", "--store", "json",
                                 "--output-dir", self.output, "--config", self.menu_config_path,
                                 "--log-level", "info", env=env)
                    reports = list(self.catalog_artifacts(library, "catalog-reports").glob("*/scan-report.json"))
                    report_path = max(reports, key=lambda report: report.stat().st_mtime_ns)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertIn("Request finished: completed", result.stdout)
                self.assertNotIn("Estimating duration from bitrate", result.stdout + result.stderr)
                log = self.session_log(result)
                self.assertIn("Estimating duration from bitrate", log)
                report = json.loads(report_path.read_text(encoding="utf-8"))
                warnings = [item for item in report["diagnostics"]
                            if item["source"] == "ffmpeg" and item["severity"] == "warning" and
                            "Estimating duration from bitrate" in item["message"]]
                for track in tracks:
                    self.assertIn(track.name, log)
                    self.assertTrue(any(track.name in item.get("filePath", "") for item in warnings),
                                    f"FFmpeg warning missing from scan report for {track.name}")
        self.assertEqual({path: path.read_bytes() for path in tracks}, original)

    def test_operation_layout_preserves_previous_output_folders(self):
        previous = []
        for name in ("FLAC", "MP3", "FIXED", "deleted", self.source.name):
            directory = self.output / name
            directory.mkdir(parents=True)
            file = directory / "previous-output.bin"
            file.write_bytes(b"previous output must remain untouched")
            previous.append(file)
        self.convert(target="flac")
        self.convert()
        repaired = self.repair(None, "--rules", "flac.picture-descriptor")
        self.assertEqual(repaired.returncode, 0, repaired.stdout + repaired.stderr)
        self.assertTrue((self.output / "repaired-metadata" / self.source.name / self.track.name).is_file())
        scanned = run(ARGS.converter, "catalog", "--store", "json", self.source, "--output-dir", self.output, "--config", self.config)
        self.assertEqual(scanned.returncode, 0, scanned.stdout + scanned.stderr)
        self.assertTrue(self.catalog_database.is_file())
        with closing(sqlite3.connect(self.catalog_database)) as connection:
            self.assertEqual(connection.execute("PRAGMA user_version").fetchone()[0], 3)
            self.assertEqual(connection.execute("SELECT COUNT(*) FROM files").fetchone()[0], 1)
        self.assertFalse((self.output / "catalog-sqlite").exists())
        for file in previous:
            self.assertEqual(file.read_bytes(), b"previous output must remain untouched")

    def test_menu_duplicate_matching_reads_shared_database_not_json_exports(self):
        source = self.work / "catalog-source"
        first_album, copied_album = source / "Album one", source / "Album copy"
        first_album.mkdir(parents=True)
        copied_album.mkdir()
        shutil.copy2(self.track, first_album / self.track.name)
        shutil.copy2(self.track, copied_album / self.track.name)
        libraries = [{"LibraryId": "f48c8cc2-4e8d-4c54-9ab8-0ad4a51e0841",
                      "isActive": True, "mediaPath": str(source), "mediaName": "Library"}]
        source_before = {
            path.relative_to(source): (path.is_dir(), path.stat().st_mtime_ns,
                None if path.is_dir() else path.read_bytes())
            for path in source.rglob("*")
        }
        catalog_database = self.work / "catalog-db" / "catalog.sqlite"
        scanned = self.legacy(libraries, "2\n\nRUN\n",
                              Catalog={"DatabasePath": str(catalog_database)})
        self.assertEqual(scanned.returncode, 0, scanned.stdout + scanned.stderr)
        self.assertFalse(self.catalog_artifacts(libraries[0]).exists())
        duplicate_result = self.legacy(libraries, "3\nALL\nRUN\nRUN\n",
                                       Catalog={"DatabasePath": str(catalog_database)})
        self.assertEqual(duplicate_result.returncode, 0, duplicate_result.stdout + duplicate_result.stderr)
        self.assertIn("shared SQLite catalog", duplicate_result.stdout)
        self.assertIn("Found 1 duplicate album pair(s) in 1 group(s)", duplicate_result.stdout)
        self.assertIn("OPEN to open the remaining album folders", duplicate_result.stdout)
        with closing(sqlite3.connect(catalog_database)) as connection:
            self.assertEqual(connection.execute("PRAGMA user_version").fetchone()[0], 3)
            self.assertEqual(connection.execute(
                "SELECT library_uid FROM libraries").fetchone()[0], libraries[0]["LibraryId"])
        source_after = {
            path.relative_to(source): (path.is_dir(), path.stat().st_mtime_ns,
                None if path.is_dir() else path.read_bytes())
            for path in source.rglob("*")
        }
        self.assertEqual(source_after, source_before)

    def test_manual_scan_flac_archive_choice_and_cancellation(self):
        (self.source / "booklet.PDF").write_bytes(b"companion")
        (self.source / "README").write_bytes(b"extensionless companion")
        second = self.work / "second"
        second.mkdir()
        second_track = second / "two.flac"
        second_track.write_bytes(self.fixture.read_bytes())
        libraries = [
            {"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"},
            {"isActive": True, "mediaPath": str(second), "mediaName": "Second"}]
        for selection in ("2\nBACK\n0\n", "2\nEXIT\n", "2\n"):
            result = self.legacy(libraries, selection)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertNotIn("Operation preview: catalog library", result.stdout)
            self.assertFalse(self.output.exists())

        result = self.legacy(libraries, "2\ninvalid\nYES\nRUN\n")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("Invalid selection. Enter NONE, BINARY, READABLE (JSON) or BOTH", result.stdout)
        self.assertIn("Original FLAC metadata archive: binary", result.stdout)
        self.assertIn("Accepted audio by extension: .flac=1", result.stdout)
        self.assertIn("Skipped files by extension: (none)=1 .pdf=1", result.stdout)
        [report_path] = self.catalog_artifacts(libraries[0], "catalog-reports").glob("*/scan-report.json")
        report = json.loads(report_path.read_text(encoding="utf-8"))
        self.assertEqual(report["fileExtensions"], {
            "acceptedAudio": {".flac": 1},
            "skippedRegularFiles": {"": 1, ".pdf": 1},
        })
        [manifest_path] = self.catalog_artifacts(libraries[0], "catalog-archives").glob("*/scan-manifest.json")
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        self.assertEqual(len(manifest["archives"]), 1)
        archive = manifest_path.parent / manifest["archives"][0]["file"]
        self.assertEqual(archive.read_bytes(), self.prefix)
        [second_manifest_path] = self.catalog_artifacts(libraries[1], "catalog-archives").glob("*/scan-manifest.json")
        second_manifest = json.loads(second_manifest_path.read_text(encoding="utf-8"))
        self.assertEqual(len(second_manifest["archives"]), 1)
        second_archive = second_manifest_path.parent / second_manifest["archives"][0]["file"]
        self.assertEqual(second_archive.read_bytes(), self.prefix)
        self.assertNotIn("ScanFlacMetadataArchives",
                         json.loads(self.menu_config_path.read_text(encoding="utf-8")))

        result = self.legacy([libraries[0], {**libraries[1], "isActive": False}],
                             "2\nLIBRARIES\n1 1\n2\nNO\nRUN\n")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("Select at least one library using distinct listed numbers.", result.stdout)
        self.assertIn("Selected libraries: 1", result.stdout)
        self.assertTrue(archive.is_file())
        self.assertTrue(second_archive.is_file())

        result = self.legacy(libraries, "2\nNO\nRUN\n", ScanFlacMetadataArchives=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("Archive original FLAC metadata [BINARY]", result.stdout)
        self.assertIn("Original FLAC metadata archive: none", result.stdout)
        self.assertCountEqual([*manifest_path.parent.parent.glob("*/scan-manifest.json"),
                               *second_manifest_path.parent.parent.glob("*/scan-manifest.json")],
                              [manifest_path, second_manifest_path])
        self.assertTrue(json.loads(self.menu_config_path.read_text(encoding="utf-8"))
                        ["ScanFlacMetadataArchives"])

        result = self.legacy(libraries, "2\n\nRUN\n", ScanFlacMetadataArchives=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(len(list(manifest_path.parent.parent.parent.glob("*/*/scan-manifest.json"))), 4)
        self.assertFalse((self.output / "catalog-json").exists())
        self.assertEqual(archive.read_bytes(), self.prefix)
        self.assertEqual(second_archive.read_bytes(), self.prefix)
        self.assertEqual(hashlib.sha256(self.track.read_bytes()).digest(), self.original_hash)
        self.assertEqual(hashlib.sha256(second_track.read_bytes()).digest(), self.original_hash)

    def test_scan_report_lists_each_skipped_regular_file(self):
        (self.source / "booklet.PDF").write_bytes(b"pdf companion")
        (self.source / "README").write_bytes(b"extensionless companion")
        nested = self.source / "extras"
        nested.mkdir()
        (nested / "notes.txt").write_bytes(b"nested companion")
        libraries = [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}]
        before = {
            path.relative_to(self.source): (path.is_dir(), path.stat().st_mtime_ns,
                None if path.is_dir() else path.read_bytes())
            for path in self.source.rglob("*")
        }

        result = self.legacy(libraries, "2\nNO\nRUN\n")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        [report_path] = self.catalog_artifacts(libraries[0], "catalog-reports").glob("*/scan-report.json")
        report = json.loads(report_path.read_text(encoding="utf-8"))
        self.assertEqual(report["schemaVersion"], 3)
        skipped = {item["path"].replace("\\", "/"): item for item in report["skippedFiles"]}
        self.assertEqual(set(skipped), {"booklet.PDF", "README", "extras/notes.txt"})
        self.assertEqual(skipped["booklet.PDF"], {
            "path": "booklet.PDF", "extension": ".pdf", "sizeBytes": len(b"pdf companion"),
            "reason": "extension_not_selected",
        })
        self.assertEqual(skipped["README"], {
            "path": "README", "extension": "", "sizeBytes": len(b"extensionless companion"),
            "reason": "extension_not_selected",
        })
        self.assertEqual(skipped["extras/notes.txt"]["extension"], ".txt")
        if ARGS.schema_checker:
            validated = run(ARGS.schema_checker,
                            Path(__file__).resolve().parents[1] / "docs" / "schemas" /
                            "scan-report-v3.schema.json", "scan-report.json", cwd=report_path.parent)
            self.assertEqual(validated.returncode, 0, validated.stdout + validated.stderr)
        after = {
            path.relative_to(self.source): (path.is_dir(), path.stat().st_mtime_ns,
                None if path.is_dir() else path.read_bytes())
            for path in self.source.rglob("*")
        }
        self.assertEqual(after, before)

    def test_catalog_preview_estimates_incremental_metadata_and_decode_work(self):
        libraries = [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}]
        first = self.legacy(libraries, "2\nNO\nBACK\n")
        self.assertEqual(first.returncode, 0, first.stdout + first.stderr)
        self.assertIn("Estimated cache reuse: 0; estimated metadata rereads: 1", first.stdout)
        self.assertIn("Estimated decode candidates: 0; compressed input: approximately 0 bytes", first.stdout)
        self.assertIn("Estimates use the current inventory and committed cache", first.stdout)
        self.assertFalse(self.catalog_database.exists())

        scanned = self.legacy(libraries, "2\nNO\nRUN\n")
        self.assertEqual(scanned.returncode, 0, scanned.stdout + scanned.stderr)
        cached = self.legacy(libraries, "2\nNO\nBACK\n")
        self.assertEqual(cached.returncode, 0, cached.stdout + cached.stderr)
        self.assertIn("Estimated cache reuse: 1; estimated metadata rereads: 0", cached.stdout)

        verified = self.legacy(libraries, "2\nVERIFY\nNO\nBACK\n")
        self.assertEqual(verified.returncode, 0, verified.stdout + verified.stderr)
        self.assertIn("Estimated cache reuse: 0; estimated metadata rereads: 1", verified.stdout)
        self.assertIn(f"Estimated decode candidates: 1; compressed input: approximately "
                      f"{self.track.stat().st_size} bytes", verified.stdout)
        disabled = self.legacy(libraries, "2\nNO\nBACK\n", Incremental=False)
        self.assertEqual(disabled.returncode, 0, disabled.stdout + disabled.stderr)
        self.assertIn("Estimated cache reuse: 0; estimated metadata rereads: 1", disabled.stdout)

    def test_catalog_findings_limit_fresh_repair_inspection(self):
        selected = self.source / "selected.flac"
        other = self.source / "unselected.flac"
        selected.write_bytes(replace_vorbis_comment_blocks(self.fixture.read_bytes(), [
            vorbis_comment_payload("Generated fixture", [
                b"ARTIST=Selected Artist", b"ARTIST=Selected Artist",
            ])
        ]))
        other.write_bytes(self.fixture.read_bytes())
        library_id = str(uuid.uuid4())
        settings = json.loads(self.config.read_text(encoding="utf-8"))
        settings["MediaDirectoryList"] = [{
            "LibraryId": library_id, "isActive": True,
            "mediaPath": str(self.source), "mediaName": "Guided repair",
        }]
        config = self.work / "guided-repair.json"
        config.write_text(json.dumps(settings), encoding="utf-8")
        cataloged = run(ARGS.converter, "catalog", self.source, "--config", config,
                        "--output-dir", self.output, env=self.config_environment())
        self.assertEqual(cataloged.returncode, 0, cataloged.stdout + cataloged.stderr)
        output_before = {
            path.relative_to(self.output): (path.is_dir(), path.stat().st_mtime_ns,
                None if path.is_dir() else path.read_bytes())
            for path in self.output.rglob("*")
        } if self.output.exists() else {}
        with closing(sqlite3.connect(self.catalog_database)) as connection:
            findings = {
                (path, code) for path, code in connection.execute(
                    "SELECT f.relative_path, x.code FROM files f "
                    "JOIN findings x ON x.file_id=f.id "
                    "WHERE f.library_id=(SELECT id FROM libraries WHERE library_uid=?)",
                    (library_id,))
            }
        self.assertIn(("selected.flac", "MISSING_TITLE"), findings)

        source_before = {
            path.relative_to(self.source): (path.stat().st_mtime_ns, path.read_bytes())
            for path in self.source.rglob("*") if path.is_file()
        }
        preview = self.repair(self.source, "--catalog-library-id", library_id,
                              "--catalog-finding", "MISSING_TITLE", "--dry-run", config=config)
        self.assertEqual(preview.returncode, 0, preview.stdout + preview.stderr)
        report = json.loads(next(line for line in preview.stdout.splitlines() if line.startswith("{")))
        self.assertEqual(report["inspectionScope"], "catalog-findings")
        self.assertEqual(report["catalogSelection"]["libraryId"], library_id)
        self.assertEqual(report["catalogSelection"]["findingCodes"], ["MISSING_TITLE"])
        self.assertEqual(report["catalogSelection"]["selectedFiles"], 1)
        self.assertFalse(report["catalogSelection"]["unselectedFilesInspected"])
        self.assertEqual(report["inspectedFiles"], 1)
        self.assertEqual({finding["source"] for finding in report["findings"]}, {"selected.flac"})
        self.assertEqual(output_before, {
            path.relative_to(self.output): (path.is_dir(), path.stat().st_mtime_ns,
                None if path.is_dir() else path.read_bytes())
            for path in self.output.rglob("*")
        } if self.output.exists() else {})
        self.assertEqual(source_before, {
            path.relative_to(self.source): (path.stat().st_mtime_ns, path.read_bytes())
            for path in self.source.rglob("*") if path.is_file()
        })

        worker_requests = [
            {"protocolVersion": 1, "requestId": "catalog-repair-ok", "type": "preview",
             "operation": "repair", "parameters": {
                 "inputPath": str(self.source), "outputDirectory": str(self.output),
                 "configPath": str(config), "dryRun": True,
                 "catalogLibraryId": library_id, "catalogFindingCodes": ["MISSING_TITLE"],
             }},
            {"protocolVersion": 1, "requestId": "catalog-repair-unpaired", "type": "preview",
             "operation": "repair", "parameters": {
                 "inputPath": str(self.source), "outputDirectory": str(self.output),
                 "configPath": str(config), "dryRun": True,
                 "catalogLibraryId": library_id,
             }},
        ]
        worker = subprocess.run([str(ARGS.converter), "--worker"],
                                input="".join(json.dumps(request) + "\n" for request in worker_requests),
                                capture_output=True, text=True, encoding="utf-8",
                                env=self.config_environment(), timeout=180)
        self.assertEqual(worker.returncode, 0, worker.stderr)
        events = [json.loads(line) for line in worker.stdout.splitlines()]
        ready = next(event for event in events if event["type"] == "ready")
        self.assertIn("repair.catalog-findings.v1", ready["features"])
        worker_completion = next(event for event in events
                                  if event.get("requestId") == "catalog-repair-ok" and
                                  event["type"] == "completed")
        self.assertEqual((worker_completion["status"], worker_completion["exitCode"]), ("succeeded", 0))
        self.assertTrue(any(event.get("requestId") == "catalog-repair-unpaired" and event["type"] == "error"
                            for event in events))

        wrong_root = self.work / "wrong-root"
        wrong_root.mkdir()
        rejected = self.repair(wrong_root, "--catalog-library-id", library_id,
                               "--catalog-finding", "MISSING_TITLE", "--dry-run", config=config)
        self.assertNotEqual(rejected.returncode, 0)
        self.assertIn("exact source root", rejected.stdout + rejected.stderr)
        self.assertEqual(source_before, {
            path.relative_to(self.source): (path.stat().st_mtime_ns, path.read_bytes())
            for path in self.source.rglob("*") if path.is_file()
        })

        selected.unlink()
        stale = self.repair(self.source, "--catalog-library-id", library_id,
                            "--catalog-finding", "MISSING_TITLE", "--dry-run", config=config)
        self.assertNotEqual(stale.returncode, 0)
        self.assertIn("candidate is missing", stale.stdout + stale.stderr)

    def test_catalog_guided_repair_resume_rejects_changed_generation(self):
        library = self.work / "guided repair job"
        library.mkdir()
        data = replace_vorbis_comment_blocks(self.repair_fixture.read_bytes(), [
            vorbis_comment_payload("Generated fixture", [
                b"ARTIST=Selected Artist", b"ARTIST=Selected Artist",
            ])
        ])
        for index in range(2):
            (library / f"repair-{index}.flac").write_bytes(data)
        library_id = str(uuid.uuid4())
        settings = json.loads(self.config.read_text(encoding="utf-8"))
        settings["MediaDirectoryList"] = [{
            "LibraryId": library_id, "isActive": True,
            "mediaPath": str(library), "mediaName": "Guided repair job",
        }]
        config = self.work / "guided-repair-job.json"
        config.write_text(json.dumps(settings), encoding="utf-8")
        catalog_args = ("catalog", library, "--config", config, "--output-dir", self.output)
        first_scan = run(ARGS.converter, *catalog_args, env=self.config_environment())
        self.assertEqual(first_scan.returncode, 0, first_scan.stdout + first_scan.stderr)

        output = self.work / "guided-repair-job-output"
        paused = run(ARGS.converter, "repair", library, "--output-dir", output, "--config", config,
                     "--catalog-library-id", library_id, "--catalog-finding", "MISSING_TITLE",
                     "--rules", "flac.duplicate-comments", "--jobs", "1",
                     env=self.job_environment(PAUSE_AFTER_ITEMS=1))
        self.assertEqual(paused.returncode, 3, paused.stdout + paused.stderr)
        env = self.job_environment()
        [record] = self.job_records(env)
        self.assertEqual((record["operation"], record["status"]), ("repair", "paused"))

        second_scan = run(ARGS.converter, *catalog_args, env=self.config_environment())
        self.assertEqual(second_scan.returncode, 0, second_scan.stdout + second_scan.stderr)
        resumed = run(ARGS.converter, "resume", record["jobId"], env=env)
        self.assertNotEqual(resumed.returncode, 0, resumed.stdout + resumed.stderr)
        self.assertIn("changed since this targeted repair job was created", resumed.stdout + resumed.stderr)
        self.assertEqual(len(list((output / "repaired-metadata" / library.name).rglob("repair-*.flac"))), 1)
        self.assertEqual({path.name for path in library.iterdir()}, {"repair-0.flac", "repair-1.flac"})

    def test_catalog_cli_archive_sink_is_explicit(self):
        config = json.loads(self.config.read_text(encoding="utf-8"))
        config["ScanFlacMetadataArchives"] = True
        config_path = self.work / "scan-archive-config.json"
        config_path.write_text(json.dumps(config), encoding="utf-8")
        command = [ARGS.converter, "catalog", self.source, "--store", "json,archive", "--output-dir", self.output,
                   "--config", config_path]
        target = self.catalog_artifacts_for_source(self.source)

        result = run(*command)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        archive_root = self.catalog_artifacts_for_source(self.source, "catalog-archives")
        manifest_path = next(archive_root.rglob("scan-manifest.json"))
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        self.assertEqual(len(manifest["archives"]), 1)
        archive = manifest_path.parent / manifest["archives"][0]["file"]
        self.assertEqual(archive.read_bytes(), self.prefix)

        library_id = str(uuid.uuid5(uuid.NAMESPACE_URL, self.source.resolve().as_uri()))
        config["Catalog"]["DatabasePath"] = str(self.work / "configured-catalog" / "catalog.sqlite")
        config["MediaDirectoryList"] = [
            {"LibraryId": library_id, "isActive": True, "mediaPath": str(self.source), "mediaName": self.source.name}]
        config_path.write_text(json.dumps(config), encoding="utf-8")
        result = run(ARGS.converter, "catalog", self.source, "--profile", "verify", "--store", "json",
                     "--output-dir", self.output, "--config", config_path)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        result = run(ARGS.converter, "duplicates", "--library-id", library_id, "--config", config_path)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

        result = run(ARGS.converter, "catalog", self.source, "--archive-flac-metadata",
                     "--output-dir", self.output, "--config", config_path)
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(archive.read_bytes(), self.prefix)
        self.assertEqual(hashlib.sha256(self.track.read_bytes()).digest(), self.original_hash)

    def test_catalog_archive_format_both_writes_binary_and_json(self):
        result = run(ARGS.converter, "catalog", self.source, "--archive-format", "both", "--output-dir", self.output,
                     "--config", self.config)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        archive_root = self.catalog_artifacts_for_source(self.source, "catalog-archives")
        manifest_path = next(archive_root.rglob("scan-manifest.json"))
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        self.assertTrue(manifest["archivePolicy"].startswith("Enabled (both)"), manifest["archivePolicy"])
        files = sorted(entry["file"] for entry in manifest["archives"])
        self.assertEqual(len(files), 2)
        self.assertTrue(files[0].endswith(".flac-metadata") and files[1] == files[0] + ".json", files)
        self.assertEqual((manifest_path.parent / files[0]).read_bytes(), self.prefix)
        self.assertIsInstance(json.loads((manifest_path.parent / files[1]).read_text(encoding="utf-8")), dict)
        self.assertFalse(list(self.output.rglob("media_out_*.json")))
        self.assertEqual(hashlib.sha256(self.track.read_bytes()).digest(), self.original_hash)

        invalid = run(ARGS.converter, "catalog", self.source, "--archive-format", "zip", "--output-dir", self.output,
                      "--config", self.config)
        self.assertNotEqual(invalid.returncode, 0)

    @unittest.skipUnless(os.name == "nt", "Windows long-path regression")
    def test_manual_scan_archive_toggle_with_long_output(self):
        long_output = self.work / ("a" * 90) / ("b" * 90)
        extended_output = Path("\\\\?\\" + str(long_output))
        libraries = [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}]
        try:
            result = self.legacy(libraries, "2\nYES\nRUN\n", OutDirectory=str(long_output))
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            target = self.catalog_artifacts(libraries[0], "catalog-archives", extended_output)
            [manifest_path] = target.glob("*/scan-manifest.json")
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
            self.assertEqual(len(manifest["archives"]), 1)
            archive = manifest_path.parent / manifest["archives"][0]["file"]
            self.assertEqual(archive.read_bytes(), self.prefix)

            result = self.legacy(libraries, "2\nNO\nRUN\n", OutDirectory=str(long_output))
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("Incremental scan cache contains 1 catalog record(s).", result.stdout)
            self.assertEqual(list(target.glob("*/scan-manifest.json")), [manifest_path])
            self.assertEqual(archive.read_bytes(), self.prefix)
            self.assertEqual(hashlib.sha256(self.track.read_bytes()).digest(), self.original_hash)
        finally:
            extended_output = "\\\\?\\" + str(long_output)
            if os.path.exists(extended_output):
                shutil.rmtree(extended_output)

    def test_catalog_discovery_failure_writes_fallback_report(self):
        missing = self.work / "missing-library"
        fallback_temp = self.work / "fallback-temp"
        fallback_temp.mkdir()
        settings = json.loads(self.config.read_text(encoding="utf-8"))
        settings.update({
            "OutDirectory": str(self.output),
            "MediaDirectoryList": [{"isActive": True, "mediaPath": str(missing),
                                    "mediaName": "Library"}],
        })
        env = self.write_menu_config(settings, dict(os.environ, TEMP=str(fallback_temp),
                                                    TMP=str(fallback_temp), TMPDIR=str(fallback_temp)))
        result = subprocess.run([str(ARGS.converter)], input="2\n\n", cwd=self.work,
                                capture_output=True, text=True, encoding="utf-8",
                                errors="replace", env=env)
        self.assertNotEqual(result.returncode, 0)
        reports = list(fallback_temp.glob("afc-scan-*/scan-report.json"))
        self.assertEqual(len(reports), 1, result.stdout + result.stderr)
        report = json.loads(reports[0].read_text(encoding="utf-8"))
        self.assertEqual(report["status"], "failed")
        self.assertTrue(any(item["code"] == "scan_preflight_failed"
                            for item in report["diagnostics"]))
        self.assertFalse(self.output.exists())

    def test_missing_json_preview_fails_without_output(self):
        libraries = [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}]
        duplicates = self.legacy(libraries, "3\n0\n")
        self.assertEqual(duplicates.returncode, 0, duplicates.stdout + duplicates.stderr)
        self.assertIn("No ready catalogs", duplicates.stdout)
        self.assertFalse(self.output.exists())
        self.assertFalse(self.catalog_database.exists())

    def test_duplicates_handles_changed_source_track_counts(self):
        self.track.unlink()
        albums = [self.source / name for name in ("first", "second")]
        for album in albums:
            album.mkdir()
            for name in ("one.flac", "two.flac"):
                (album / name).write_bytes(self.fixture.read_bytes())
        library_id = str(uuid.uuid5(uuid.NAMESPACE_URL, self.source.resolve().as_uri()))
        settings = json.loads(self.config.read_text(encoding="utf-8"))
        settings["MediaDirectoryList"] = [
            {"LibraryId": library_id, "isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}]
        settings["DuplicatePartialMatches"] = True
        settings["DuplicatePartialMinCoverage"] = 50
        config = self.work / "duplicate-counts-config.json"
        config.write_text(json.dumps(settings), encoding="utf-8")
        for first_count, second_count in ((2, 1), (1, 2), (2, 0), (0, 2), (2, 2)):
            with self.subTest(first_count=first_count, second_count=second_count):
                for album, count in zip(albums, (first_count, second_count)):
                    for index, name in enumerate(("one.flac", "two.flac")):
                        track = album / name
                        if index < count:
                            track.write_bytes(self.fixture.read_bytes())
                        else:
                            track.unlink(missing_ok=True)
                sources_before = {path: path.read_bytes() for path in self.source.rglob("*.flac")}
                cataloged = run(ARGS.converter, "catalog", self.source, "--profile", "verify",
                                "--full-rescan", "--allow-mass-removal", "--output-dir", self.output,
                                "--config", config)
                self.assertEqual(cataloged.returncode, 0, cataloged.stdout + cataloged.stderr)
                result = run(ARGS.converter, "duplicates", "--library-id", library_id, "--config", config)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                if first_count == 0 or second_count == 0:
                    self.assertIn("Found 0 duplicate album pair(s)", result.stdout)
                else:
                    self.assertEqual(result.stdout.count("Potentially duplicated albums ["), 1)
                if first_count > 0 and second_count > 0 and first_count != second_count:
                    self.assertIn(f"Album track count differs: {first_count} vs {second_count}", result.stdout)
                    self.assertIn("Unmatched scanned track [", result.stdout)
                self.assertEqual({path: path.read_bytes() for path in self.source.rglob("*.flac")},
                                 sources_before)

    def test_mp3_partial_completion_counts_only_installed_outputs(self):
        second = self.work / "second"
        second.mkdir()
        corrupt = second / "corrupt.flac"
        corrupt.write_bytes(self.fixture.read_bytes()[:50])
        (self.source / "cover.png").write_bytes(self.image)
        libraries = [
            {"isActive": True, "mediaPath": str(self.source), "mediaName": "First"},
            {"isActive": True, "mediaPath": str(second), "mediaName": "Second"}]
        result = self.legacy(libraries)
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assert_summary(result, "Partially completed", 1, "audio files", copied=1, failed=1)
        self.assertRegex(result.stdout, r"Conversion overall: 2/3 files \(66%\).* \[stopped\]")
        self.assertNotRegex(result.stdout, r"Conversion overall:.* \[done\]")
        first_output = self.output / "converted-mp3" / "First"
        self.assertTrue((first_output / self.mp3().name).exists())
        self.assertEqual((first_output / "cover.png").read_bytes(), self.image)
        self.assertFalse((self.output / "converted-mp3" / "Second" / "corrupt.mp3").exists())
        self.assertEqual(corrupt.read_bytes(), self.fixture.read_bytes()[:50])
        self.assertEqual(hashlib.sha256(self.track.read_bytes()).digest(), self.original_hash)
        self.assertIn("Output location: " + str(first_output), result.stdout)
        failed_output = next((self.output / "converted-mp3").glob("ERROR_*_Second"))
        self.assertIn("Output location: " + str(failed_output), result.stdout)
        self.assertIn("unattempted work is not counted as failed", result.stdout)

    def test_flac_partial_completion_preserves_sources_and_completed_outputs(self):
        second = self.work / "second"
        second.mkdir()
        corrupt = second / "corrupt.flac"
        corrupt.write_bytes(self.fixture.read_bytes()[:50])
        result = self.legacy([
            {"isActive": True, "mediaPath": str(self.source), "mediaName": "First"},
            {"isActive": True, "mediaPath": str(second), "mediaName": "Second"}],
            MENU_CONVERT_FLAC + "RUN\n")
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assert_summary(result, "Partially completed", 1, "audio files", failed=1)
        self.assertEqual(hashlib.sha256(self.track.read_bytes()).digest(), self.original_hash)
        self.assertTrue((self.output / "normalized-flac" / "First" / self.track.name).exists())
        self.assertFalse((self.output / "normalized-flac" / "Second" / "corrupt.flac").exists())
        self.assertEqual(corrupt.read_bytes(), self.fixture.read_bytes()[:50])
        self.assertIn("Failure does not imply rollback", result.stdout)

    def test_convert_update_keeps_current_outputs_and_replaces_changed_ones(self):
        changed = self.source / "changed.flac"
        changed.write_bytes(self.fixture.read_bytes())
        (self.source / "cover.png").write_bytes(self.image)
        self.convert()
        destination = self.destination()
        kept, replaced = self.mp3(), destination / "changed.mp3"
        kept_stamp = kept.stat().st_mtime_ns
        self.assertIn("--update", self.convert(success=False).stdout)
        rejected = run(ARGS.converter, "convert", self.source, "--output-dir", self.output,
                       "--config", self.config, "--update", "--overwrite")
        self.assertNotEqual(rejected.returncode, 0)
        stale = time.time() - 3600
        os.utime(replaced, (stale, stale))
        added = self.source / "added.flac"
        added.write_bytes(self.fixture.read_bytes())
        sources = {p: p.read_bytes() for p in self.source.iterdir()}

        result = self.convert("--update")
        self.assertIn("Update: 1 audio and 1 companion destinations are up to date and kept.", result.stdout)
        self.assertEqual(kept.stat().st_mtime_ns, kept_stamp)
        self.assertGreater(replaced.stat().st_mtime, stale + 60)
        self.assertTrue((destination / "added.mp3").is_file())
        report = self.audit(destination)
        self.assertEqual(report["status"], "completed")
        self.assertTrue(report["updateMode"])
        self.assertEqual(report["counts"]["upToDateAudio"], 1)
        self.assertEqual(report["counts"]["upToDateCompanions"], 1)
        self.assertEqual(report["counts"]["installedAudio"], 2)
        self.assertIn(self.name, report["upToDate"])
        self.assertEqual({p: p.read_bytes() for p in self.source.iterdir()}, sources)

        again = run(ARGS.converter, "convert", self.source, "--output-dir", self.output,
                    "--config", self.config, "--to", "mp3", "--update", env=dict(os.environ, LOCALAPPDATA=str(self.work / "local-app-data")))
        self.assertEqual(again.returncode, 0, again.stdout + again.stderr)
        self.assertEqual(kept.stat().st_mtime_ns, kept_stamp)
        self.assertTrue((destination / "conversion-audit.json").is_file())

    def test_convert_update_requires_a_policy_for_unverified_outputs(self):
        self.convert()
        destination = self.destination()
        output = self.mp3()
        original = output.read_bytes()

        rejected = run(ARGS.converter, "convert", self.source, "--output-dir", self.output,
                       "--config", self.config, "--to", "mp3", "--update", "--mp3-quality", "2",
                       env=dict(os.environ, LOCALAPPDATA=str(self.work / "local-app-data")))
        self.assertNotEqual(rejected.returncode, 0, rejected.stdout + rejected.stderr)
        self.assertIn("--unverified-output rebuild or keep", rejected.stdout + rejected.stderr)
        self.assertEqual(output.read_bytes(), original)

        kept = run(ARGS.converter, "convert", self.source, "--output-dir", self.output,
                   "--config", self.config, "--to", "mp3", "--update", "--mp3-quality", "2",
                   "--unverified-output", "keep",
                   env=dict(os.environ, LOCALAPPDATA=str(self.work / "local-app-data")))
        self.assertEqual(kept.returncode, 0, kept.stdout + kept.stderr)
        self.assertEqual(output.read_bytes(), original)
        keep_report = self.audit(destination)
        self.assertEqual(keep_report["counts"]["keptUnverifiedOutputs"], 1)

        rebuilt = run(ARGS.converter, "convert", self.source, "--output-dir", self.output,
                      "--config", self.config, "--to", "mp3", "--update", "--mp3-quality", "2",
                      "--unverified-output", "rebuild",
                      env=dict(os.environ, LOCALAPPDATA=str(self.work / "local-app-data")))
        self.assertEqual(rebuilt.returncode, 0, rebuilt.stdout + rebuilt.stderr)
        self.assertNotEqual(output.read_bytes(), original)
        self.assertEqual(self.audit(destination)["counts"]["installedAudio"], 1)

    def test_convert_update_reports_orphan_outputs_without_deleting_them(self):
        self.convert()
        destination = self.destination()
        output = self.mp3()
        original = output.read_bytes()
        self.track.unlink()

        result = run(ARGS.converter, "convert", self.source, "--output-dir", self.output,
                     "--config", self.config, "--to", "mp3", "--update",
                     env=dict(os.environ, LOCALAPPDATA=str(self.work / "local-app-data")))
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(output.read_bytes(), original)
        report = self.audit(destination)
        self.assertEqual(report["counts"]["orphanOutputs"], 1, (result.stdout, report))
        self.assertIn(output.name, report["orphanOutputs"][0])

    def test_convert_parallel_jobs_install_every_file(self):
        for index in range(6):
            album = self.source / f"album {index}"
            album.mkdir()
            (album / f"track {index}.flac").write_bytes(self.fixture.read_bytes())
        result = self.convert("--jobs", "4", target="flac")
        self.assertIn("with 4 parallel job(s)", result.stdout)
        report = self.audit(self.destination("flac"))
        self.assertEqual(report["parallelJobs"], 4)
        self.assertEqual(report["counts"]["installedAudio"], 7)
        self.assertTrue(all(item["status"] == "installed" for item in report["files"]))
        for invalid in ("17", "-1", "x"):
            refused = run(ARGS.converter, "convert", self.source, "--output-dir", self.work / "unused",
                          "--config", self.config, "--jobs", invalid)
            self.assertNotEqual(refused.returncode, 0)
            self.assertFalse((self.work / "unused").exists())

    def test_convert_continue_on_error_records_failures_and_converts_the_rest(self):
        corrupt = self.source / "corrupt.flac"
        corrupt.write_bytes(self.fixture.read_bytes()[:50])
        (self.source / "later.flac").write_bytes(self.fixture.read_bytes())
        result = self.convert("--continue-on-error", "--jobs", "2", success=False)
        self.assertIn("completed with errors", result.stdout)
        destination = self.destination()
        self.assertTrue(destination.is_dir())
        self.assertFalse(list((self.output / "converted-mp3").glob("ERROR_*")))
        self.assertTrue(self.mp3().is_file())
        self.assertTrue((destination / "later.mp3").is_file())
        self.assertFalse((destination / "corrupt.mp3").exists())
        self.assertFalse((destination / ".conversion-in-progress").exists())
        report = self.audit(destination)
        self.assertEqual(report["status"], "completed-with-errors")
        self.assertTrue(report["continueOnError"])
        self.assertEqual(report["counts"]["failed"], 1)
        failed = [item for item in report["files"] if item["status"] == "failed"]
        self.assertEqual(len(failed), 1)
        self.assertTrue(failed[0]["errorType"])
        self.assertEqual(corrupt.read_bytes(), self.fixture.read_bytes()[:50])

        corrupt.write_bytes(self.fixture.read_bytes())
        self.convert("--update", "--stop-on-error")
        self.assertTrue((destination / "corrupt.mp3").is_file())
        self.assertEqual(self.audit(destination)["status"], "completed")

    def test_mp3_converts_lossless_non_flac_sources_and_skips_lossy(self):
        album = self.source / "Mixed"
        album.mkdir()
        tags = ["-metadata", "title=Lossless title", "-metadata", "artist=Lossless artist",
                "-metadata", "album=Lossless album"]
        tone = ["-v", "error", "-f", "lavfi", "-i", "sine=frequency=997:sample_rate=44100:duration=1.3", "-ac", "2"]
        checked(ARGS.ffmpeg, *tone, "-c:a", "pcm_s16le", *tags, album / "wave.wav")
        checked(ARGS.ffmpeg, *tone, "-c:a", "wavpack", *tags, album / "pack.wv")
        checked(ARGS.ffmpeg, *tone, "-c:a", "alac", *tags, album / "apple.m4a")
        self.make_aac_m4a(album / "lossy.m4a", 44100)
        sources = {p: p.read_bytes() for p in album.iterdir()}

        self.convert()
        destination = self.destination() / "Mixed"
        for name in ("wave", "pack", "apple"):
            output = destination / f"{name}.mp3"
            probe = self.probe(output)
            self.assertEqual(probe["streams"][0]["codec_name"], "mp3", name)
            format_tags = {k.lower(): v for k, v in probe["format"].get("tags", {}).items()}
            self.assertEqual(format_tags.get("title"), "Lossless title", name)
            self.assertEqual(format_tags.get("artist"), "Lossless artist", name)
        self.assertFalse((destination / "lossy.mp3").exists())
        report = self.audit(self.destination())
        self.assertEqual(report["status"], "completed")
        self.assertTrue(any(Path(p).name == "lossy.m4a" for p in report["skippedAudio"]))
        for item in report["files"]:
            self.assertFalse(any(resource["fatal"] for resource in item["resources"]), item)
        self.assertEqual({p: p.read_bytes() for p in album.iterdir()}, sources)

    def test_mp3_lossy_source_policy_copies_or_transcodes(self):
        album = self.source / "Lossy"
        album.mkdir()
        tone = ["-v", "error", "-f", "lavfi", "-i", "sine=frequency=997:sample_rate=48000:duration=1.3", "-ac", "2"]
        self.make_aac_m4a(album / "aac.m4a", 44100)
        checked(ARGS.ffmpeg, *tone, "-c:a", "libmp3lame", "-q:a", "4",
                "-metadata", "title=Already MP3", album / "already.mp3")
        checked(ARGS.ffmpeg, *tone, "-c:a", "libopus", "-b:a", "96k",
                "-metadata", "title=Opus title", album / "voice.opus")
        sources = {p: p.read_bytes() for p in album.iterdir()}
        destination = self.destination() / "Lossy"

        self.convert("--lossy-sources", "copy", "--playlists")
        for source in album.iterdir():
            self.assertEqual((destination / source.name).read_bytes(), sources[source], source.name)
        self.assertFalse((destination / "aac.mp3").exists())
        self.assertEqual((destination / "Lossy.m3u8").read_text(encoding="utf-8"),
                         "#EXTM3U\naac.m4a\nalready.mp3\nvoice.opus\n")
        report = self.audit(self.destination())
        self.assertEqual(report["status"], "completed")
        self.assertEqual(report["lossySources"], "copy")
        self.assertEqual(report["counts"]["copiedLossyAudio"], 3)
        self.assertEqual(report["skippedAudio"], [])

        shutil.rmtree(self.output)
        self.convert("--lossy-sources", "transcode")
        for name, title in (("aac", None), ("voice", "Opus title")):
            probe = self.probe(destination / f"{name}.mp3")
            self.assertEqual(probe["streams"][0]["codec_name"], "mp3", name)
            if title:
                format_tags = {k.lower(): v for k, v in probe["format"].get("tags", {}).items()}
                self.assertEqual(format_tags.get("title"), title)
        self.assertFalse((destination / "aac.m4a").exists())
        self.assertEqual((destination / "already.mp3").read_bytes(), sources[album / "already.mp3"])
        report = self.audit(self.destination())
        self.assertEqual(report["status"], "completed", report)
        self.assertEqual(report["lossySources"], "transcode")
        self.assertEqual([Path(p).name for p in report["copiedLossyAudio"]], ["already.mp3"])
        self.assertEqual({p: p.read_bytes() for p in album.iterdir()}, sources)

    def test_mp3_max_artwork_size_resizes_only_oversized_pictures(self):
        large_path = self.work / "large.jpg"
        png_path = self.work / "large.png"
        checked(ARGS.ffmpeg, "-v", "error", "-f", "lavfi", "-i", "testsrc=size=1600x1200", "-frames:v", "1",
                "-pix_fmt", "yuvj420p", large_path)
        checked(ARGS.ffmpeg, "-v", "error", "-f", "lavfi", "-i", "testsrc=size=800x600", "-frames:v", "1",
                png_path)
        large = large_path.read_bytes()
        large_png = png_path.read_bytes()
        source = self.fixture.read_bytes()
        metadata, offset = blocks(source)
        metadata = [(kind, payload) for kind, payload in metadata if kind != 6]
        metadata += [(6, picture(large, 3, "Front", b"image/jpeg", (1600, 1200, 24))),
                     (6, picture(self.image, 4, "Back")),
                     (6, picture(large_png, 5, "Leaflet"))]
        self.track.write_bytes(b"fLaC" + b"".join(
            bytes([kind | (128 if index == len(metadata) - 1 else 0)]) +
            len(payload).to_bytes(3, "big") + payload
            for index, (kind, payload) in enumerate(metadata)) + source[offset:])
        self.original_hash = hashlib.sha256(self.track.read_bytes()).digest()

        self.convert("--max-artwork-size", "500")
        sizes = sorted((s["width"], s["height"]) for s in self.probe(self.mp3())["streams"]
                       if s.get("disposition", {}).get("attached_pic"))
        self.assertEqual(sizes, sorted([png_descriptor(self.image)[:2], (500, 375), (500, 375)]))
        apic = [payload for name, payload in id3_frames(self.mp3().read_bytes()) if name == b"APIC"]
        self.assertTrue(any(payload.endswith(self.image) for payload in apic))
        self.assertFalse(any(payload.endswith(large) for payload in apic))
        report = self.audit(self.destination())
        self.assertEqual(report["status"], "completed", report)
        self.assertEqual(report["maxArtworkSize"], 500)
        resources = report["files"][0]["resources"]
        self.assertEqual(sum(item["resource"] == "picture-payload" and item["status"] == "Normalized" and
                             "Verified image resized" in item["detail"] for item in resources), 2, resources)
        self.assertFalse(any(item["fatal"] for item in resources))

        shutil.rmtree(self.output)
        self.convert()
        apic = [payload for name, payload in id3_frames(self.mp3().read_bytes()) if name == b"APIC"]
        self.assertTrue(any(payload.endswith(large) for payload in apic))
        self.assertEqual(self.audit(self.destination())["maxArtworkSize"], 0)

    def test_mp3_replaygain_album_tags_match_ebur128(self):
        album = self.source / "Gain"
        album.mkdir()
        levels = {"loud.flac": ("440", "-6dB"), "quiet.flac": ("1000", "-24dB")}
        for name, (frequency, volume) in levels.items():
            checked(ARGS.ffmpeg, "-v", "error", "-f", "lavfi", "-i",
                    f"sine=frequency={frequency}:sample_rate=44100:duration=4", "-ac", "2",
                    "-af", f"volume={volume}", "-sample_fmt", "s16", "-c:a", "flac",
                    "-metadata", "REPLAYGAIN_TRACK_GAIN=+9.99 dB", album / name)
        sources = {p: p.read_bytes() for p in album.iterdir()}

        def loudness(*inputs):
            args = [item for path in inputs for item in ("-i", path)]
            graph = (f"{''.join(f'[{i}]' for i in range(len(inputs)))}concat=n={len(inputs)}:v=0:a=1,ebur128"
                     if len(inputs) > 1 else "ebur128")
            output = checked(ARGS.ffmpeg, "-hide_banner", "-nostats", *args, "-filter_complex", graph,
                             "-f", "null", "-").stderr
            return float(re.findall(r"I:\s+(-?[\d.]+) LUFS", output)[-1])

        self.convert("--replaygain", "album")
        destination = self.destination() / "Gain"
        album_gains = set()
        for name in levels:
            tags = {k.upper(): v for k, v in
                    self.probe(destination / Path(name).with_suffix(".mp3"))["format"]["tags"].items()}
            track_gain = float(tags["REPLAYGAIN_TRACK_GAIN"].removesuffix(" dB"))
            self.assertAlmostEqual(track_gain, -18 - loudness(album / name), delta=0.15, msg=name)
            self.assertLess(float(tags["REPLAYGAIN_TRACK_PEAK"]), 1.0)
            album_gains.add(tags["REPLAYGAIN_ALBUM_GAIN"])
        self.assertEqual(len(album_gains), 1)
        album_gain = float(album_gains.pop().removesuffix(" dB"))
        self.assertAlmostEqual(album_gain, -18 - loudness(*(album / name for name in levels)), delta=0.15)
        report = self.audit(self.destination())
        self.assertEqual(report["status"], "completed", report)
        self.assertEqual(report["replayGain"], "album")
        for entry in report["files"]:
            self.assertFalse(any(item["fatal"] for item in entry["resources"]), entry)
        self.assertEqual({p: p.read_bytes() for p in album.iterdir()}, sources)

        result = self.convert("--replaygain", "track", target="flac", success=False)
        self.assertIn("--replaygain require --to mp3, opus or aac", result.stdout + result.stderr)

    def test_split_cue_cuts_single_file_album_into_tagged_tracks(self):
        album = self.source / "Image"
        album.mkdir()
        checked(ARGS.ffmpeg, "-v", "error", "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=44100:duration=9",
                "-ac", "2", "-sample_fmt", "s16", "-c:a", "flac", "-metadata", "ALBUM=Image Album",
                "-metadata", "TITLE=Whole image", "-metadata", "REPLAYGAIN_TRACK_GAIN=-3.00 dB",
                "-metadata", "REPLAYGAIN_TRACK_PEAK=0.5", album / "image.flac")
        cover = self.work / "cue-cover.png"
        checked(ARGS.ffmpeg, "-v", "error", "-f", "lavfi", "-i", "testsrc=size=128x96", "-frames:v", "1", cover)
        self.with_pictures(album / "image.flac", [picture(cover.read_bytes(), 3, "Front")])
        (album / "image.cue").write_text(
            'REM DATE 2001\nPERFORMER "Cue Artist"\nTITLE "Cue Album"\nFILE "IMAGE.flac" WAVE\n'
            '  TRACK 01 AUDIO\n    TITLE "Intro"\n    INDEX 01 00:00:00\n'
            '  TRACK 02 AUDIO\n    TITLE "Two/Parts"\n    PERFORMER "Guest"\n    INDEX 01 00:03:00\n'
            '  TRACK 03 AUDIO\n    TITLE "Outro"\n    INDEX 01 00:06:37\n'
            # A trailing data track's TITLE/PERFORMER must not replace the album values.
            '  TRACK 04 MODE1/2352\n    TITLE "Data Session"\n    PERFORMER "Data"\n    INDEX 01 00:08:00\n',
            encoding="utf-8")
        sources = {p: p.read_bytes() for p in album.iterdir()}
        # "auto" keeps source ReplayGain tags, which split tracks must not inherit as track gain.
        settings = json.loads(self.config.read_text(encoding="utf-8"))
        settings["TagIssueResolution"] = "auto"
        self.config = self.work / "cue-auto-tag-issues.json"
        self.config.write_text(json.dumps(settings), encoding="utf-8")

        self.convert("--split-cue", "--replaygain", "album", "--playlists", "--max-artwork-size", "64")
        destination = self.destination() / "Image"
        expected = {"01 - Intro.mp3": ("Intro", "1/3", "Cue Artist", 3.0),
                    "02 - TwoParts.mp3": ("Two/Parts", "2/3", "Guest", 3.0 + 37 / 75),
                    "03 - Outro.mp3": ("Outro", "3/3", "Cue Artist", 3.0 - 37 / 75)}
        self.assertEqual(sorted(p.name for p in destination.iterdir()),
                         sorted([*expected, "Image.m3u8"]))
        for name, (title, track, artist, duration) in expected.items():
            probe = self.probe(destination / name)
            tags = {k.upper(): v for k, v in probe["format"]["tags"].items()}
            self.assertEqual((tags["TITLE"], tags["TRACK"], tags["ARTIST"], tags["ALBUM"]),
                             (title, track, artist, "Cue Album"), name)
            self.assertIn("REPLAYGAIN_ALBUM_GAIN", tags)
            self.assertAlmostEqual(float(probe["format"]["duration"]), duration, delta=0.1, msg=name)
            self.assertEqual([(s["width"], s["height"]) for s in probe["streams"]
                              if s.get("disposition", {}).get("attached_pic")], [(64, 48)])
        self.assertEqual((destination / "Image.m3u8").read_text(encoding="utf-8"),
                         "#EXTM3U\n" + "".join(f"{name}\n" for name in sorted(expected)))
        report = self.audit(self.destination())
        self.assertEqual((report["status"], report["splitCueSheets"], report["counts"]["splitCueImages"]),
                         ("completed", True, 1), report)
        self.assertTrue(any(item["name"] == "cue-split" for entry in report["files"] for item in entry["resources"]))
        self.assertEqual(sum("Verified image resized" in item["detail"]
                             for entry in report["files"] for item in entry["resources"]), 3)
        self.assertEqual({p: p.read_bytes() for p in album.iterdir()}, sources)

        result = run(ARGS.converter, "convert", self.source, "--output-dir", self.output, "--config", self.config,
                     "--to", "mp3", "--split-cue", "--replaygain", "album", "--playlists", "--max-artwork-size", "64",
                     "--update",
                     env=dict(os.environ, LOCALAPPDATA=str(self.work / "local-app-data")))
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("all 6 destinations are up to date", result.stdout)

        self.convert("--overwrite")
        self.assertTrue((destination / "image.mp3").is_file())
        self.assertTrue((destination / "image.cue").is_file())

        for target, extension in (("opus", ".opus"), ("aac", ".m4a")):
            with self.subTest(target=target):
                self.convert("--split-cue", target=target)
                track = self.destination(target) / "Image" / f"02 - TwoParts{extension}"
                probe = self.probe(track)
                tags = {k.upper(): v for k, v in {**probe["format"].get("tags", {}),
                                                   **probe["streams"][0].get("tags", {})}.items()}
                self.assertEqual((tags["TITLE"], tags["ARTIST"]), ("Two/Parts", "Guest"), tags)
                # Without ReplayGain the whole-image track gain must not be copied to each track.
                self.assertFalse([key for key in tags if "TRACK_GAIN" in key or "TRACK_PEAK" in key], tags)
                self.assertAlmostEqual(float(probe["format"]["duration"]), 3.0 + 37 / 75, delta=0.1)
                self.assertFalse((track.parent / "image.cue").exists())

    def test_opus_and_aac_targets_preserve_tags_pictures_and_loudness(self):
        source_pictures = self.picture_payloads(self.track)
        self.assertEqual(len(source_pictures), 2)
        # Every picture keeps its exact payload, not only the first mapped one.
        self.convert()
        self.assertEqual(self.picture_payloads(self.destination() / Path(self.name).with_suffix(".mp3")),
                         source_pictures)
        for target, extension, codec, rate in (("opus", ".opus", "opus", 48000), ("aac", ".m4a", "aac", None)):
            with self.subTest(target=target):
                self.convert("--bitrate", "96" if target == "opus" else "128", "--replaygain", "track",
                             target=target)
                output = self.destination(target) / Path(self.name).with_suffix(extension)
                info = self.probe(output)
                audio = next(s for s in info["streams"] if s["codec_type"] == "audio")
                self.assertEqual(audio["codec_name"], codec)
                if rate:
                    self.assertEqual(int(audio["sample_rate"]), rate)
                self.assertEqual(self.picture_payloads(output), source_pictures)
                report = self.audit(self.destination(target))
                self.assertEqual(report["status"], "completed", report)
                self.assertEqual(report["target"], {"opus": "Opus", "aac": "AAC"}[target])
                self.assertEqual(report["bitrateKbps"], 96 if target == "opus" else 128)
                resources = report["files"][0]["resources"]
                self.assertFalse(any(item["fatal"] for item in resources), resources)
                gain_keys = {item["name"] for item in resources if item["resource"] == "tags"
                             and ("replaygain" in item["name"] or item["name"].startswith("r128_"))}
                if target == "opus":
                    self.assertEqual(gain_keys, {"r128_track_gain"})
                else:
                    self.assertEqual(gain_keys, {"replaygain_track_gain", "replaygain_track_peak"})
                self.assertTrue(any(item["resource"] == "tags" and item["name"] == "title" and
                                    item["status"] in ("Preserved", "Normalized") for item in resources))
        for target, arguments, message in (
                ("mp3", ("--bitrate", "128"), "--bitrate requires --to opus or --to aac"),
                ("aac", ("--bitrate", "16"), "outside the target range"),
                ("opus", ("--mp3-quality", "2"), "--mp3-quality requires --to mp3")):
            result = self.convert(*arguments, target=target, success=False)
            self.assertIn(message, result.stdout + result.stderr)

    def test_conversion_presets_fill_unset_options_and_reject_conflicts(self):
        settings = json.loads(self.config.read_text(encoding="utf-8"))
        settings["Presets"] = {
            "small-opus": {"Target": "opus", "BitrateKbps": 64, "ReplayGain": "track", "LossySources": "copy"},
            "lossless": {"Target": "flac"},
        }
        config = self.work / "preset-config.json"
        config.write_text(json.dumps(settings), encoding="utf-8")

        result = self.convert("--preset", "small-opus", target=None, config=config)
        self.assertIn("Conversion preset 'small-opus' (opus)", result.stdout + result.stderr)
        report = self.audit(self.destination("opus"))
        self.assertEqual((report["target"], report["bitrateKbps"], report["replayGain"], report["lossySources"]),
                         ("Opus", 64, "track", "copy"))

        self.convert("--preset", "small-opus", "--bitrate", "96", "--replaygain", "off", "--overwrite",
                     target="opus", config=config)
        report = self.audit(self.destination("opus"))
        self.assertEqual((report["bitrateKbps"], report["replayGain"]), (96, "off"))

        for arguments, target, message in (
                (("--preset", "small-opus"), "aac", "Preset 'small-opus' converts to opus"),
                (("--preset", "missing"), None, "unknown preset 'missing'. Configured presets: small-opus, lossless"),
                (("--preset", "lossless", "--bitrate", "96"), None, "A bitrate applies only to Opus and AAC"),
                (("--bitrate", "96"), None, "require --to or --preset")):
            with self.subTest(arguments=arguments):
                result = self.convert(*arguments, target=target, config=config, success=False)
                self.assertIn(message, result.stdout + result.stderr)
        self.assertFalse(self.destination("aac").exists())

        settings["Presets"] = {"bad": {"Target": "flac", "BitrateKbps": 64}}
        config.write_text(json.dumps(settings), encoding="utf-8")
        result = self.convert(target="flac", config=config, success=False)
        self.assertIn("Presets.bad.BitrateKbps applies only to Target opus or aac", result.stdout + result.stderr)

    def flac_format(self, path):
        stream = self.probe(path)["streams"][0]
        return int(stream["sample_rate"]), int(stream["bits_per_raw_sample"]), stream["channels"]

    def test_flac_format_policies_apply_per_run_and_never_change_the_config(self):
        album = self.source / "Policies"
        album.mkdir()
        tone = ["-v", "error", "-f", "lavfi", "-i"]
        checked(ARGS.ffmpeg, *tone, "sine=frequency=997:sample_rate=96000:duration=1", "-ac", "2",
                "-c:a", "pcm_s24le", album / "hires.wav")
        checked(ARGS.ffmpeg, *tone, "sine=frequency=997:sample_rate=88200:duration=1", "-ac", "2",
                "-c:a", "pcm_s16le", album / "odd.wav")
        checked(ARGS.ffmpeg, *tone, "sine=frequency=997:sample_rate=48000:duration=1", "-af",
                "pan=5.1|c0=c0|c1=c0|c2=c0|c3=c0|c4=c0|c5=c0", "-c:a", "pcm_s16le", album / "surround.wav")
        sources = {p: p.read_bytes() for p in album.iterdir()}
        config_text = self.config.read_text(encoding="utf-8")
        destination = self.destination("flac") / "Policies"

        def converted(*flac_set, **keywords):
            if self.output.exists():
                shutil.rmtree(self.output)
            arguments = [item for setting in flac_set for item in ("--flac-set", setting)]
            return self.convert(*arguments, target="flac", **keywords)

        converted()
        self.assertEqual([self.flac_format(destination / f"{name}.flac") for name in ("hires", "odd", "surround")],
                         [(44100, 16, 2), (44100, 16, 2), (44100, 16, 6)])
        self.assertNotIn("flacOverrides", self.audit(self.destination("flac")))

        converted("SampleRateMode=keep", "BitDepthMode=keep")
        self.assertEqual([self.flac_format(destination / f"{name}.flac") for name in ("hires", "odd", "surround")],
                         [(96000, 24, 2), (88200, 16, 2), (48000, 16, 6)])
        self.assertEqual(self.audit(self.destination("flac"))["flacOverrides"],
                         {"SampleRateMode": "keep", "BitDepthMode": "keep"})

        converted("SampleRateMode=cap", "SampleRateHz=48000", "BitDepthMode=cap", "BitsPerSample=16")
        self.assertEqual([self.flac_format(destination / f"{name}.flac") for name in ("hires", "odd", "surround")],
                         [(48000, 16, 2), (48000, 16, 2), (48000, 16, 6)])

        converted("SampleRateMode=family", "SampleRateHz=48000", "BitDepthMode=keep")
        self.assertEqual([self.flac_format(destination / f"{name}.flac") for name in ("hires", "odd", "surround")],
                         [(48000, 24, 2), (44100, 16, 2), (48000, 16, 6)])

        converted("Channels.Downmix=stereo", "Encoder.FrameSize=1024", "CompressionLevel=8")
        self.assertEqual(self.flac_format(destination / "surround.flac"), (44100, 16, 2))
        streaminfo = blocks((destination / "surround.flac").read_bytes())[0][0][1]
        self.assertEqual(int.from_bytes(streaminfo[2:4], "big"), 1024)
        self.assertEqual(self.audit(self.destination("flac"))["flacOverrides"],
                         {"Channels": {"Downmix": "stereo"}, "Encoder": {"FrameSize": 1024}, "CompressionLevel": 8})

        for setting, message in (("SampleRateMode=bogus", "SampleRateMode"), ("Sample.Bad=1", "unknown setting Sample"),
                                 ("Channels.Downmix", "expects Key=Value"), ("BitsPerSample=20", "BitsPerSample")):
            with self.subTest(setting=setting):
                if self.output.exists():
                    shutil.rmtree(self.output)
                result = self.convert("--flac-set", setting, target="flac", success=False)
                self.assertIn(message, result.stdout + result.stderr)
                self.assertFalse(self.output.exists())
        result = self.convert("--flac-set", "Channels.Downmix=stereo", target="mp3", success=False)
        self.assertIn("--flac-set requires FLAC output", result.stdout + result.stderr)

        self.assertEqual(self.config.read_text(encoding="utf-8"), config_text)
        self.assertEqual({p: p.read_bytes() for p in album.iterdir()}, sources)

    def test_flac_sources_tags_and_existing_files_follow_the_run_settings(self):
        album = self.source / "Legacy"
        album.mkdir()
        tone = ["-v", "error", "-f", "lavfi", "-i", "sine=frequency=997:sample_rate=44100:duration=1", "-ac", "2"]
        legacy = album / "legacy.flac"
        checked(ARGS.ffmpeg, *tone, "-sample_fmt", "s16", "-compression_level", "0", "-c:a", "flac",
                "-metadata", "ALBUM ARTIST=Band", "-metadata", "YEAR=1999",
                "-metadata", "TITLE=Legacy", "-metadata", "REPLAYGAIN_TRACK_GAIN=+9.99 dB", legacy)
        legacy.write_bytes(add_vorbis_comments(legacy.read_bytes(), ["TRACK=3"]))
        checked(ARGS.ffmpeg, "-v", "error", "-f", "lavfi", "-i", "sine=frequency=997:sample_rate=48000:duration=1",
                "-ac", "2", "-sample_fmt", "s16", "-c:a", "flac", "-compression_level", "0", album / "other.flac")
        checked(ARGS.ffmpeg, *tone, "-c:a", "pcm_s16be", album / "tone.aif")
        checked(ARGS.ffmpeg, *tone, "-c:a", "libmp3lame", album / "lossy.mp3")
        self.make_aac_m4a(album / "lossy.m4a", 44100)
        sources = {p: p.read_bytes() for p in album.iterdir()}
        destination = self.destination("flac") / "Legacy"

        def converted(*flac_set):
            if self.output.exists():
                shutil.rmtree(self.output)
            arguments = [item for setting in flac_set for item in ("--flac-set", setting)]
            self.convert(*arguments, target="flac")
            return sorted(p.name for p in destination.iterdir() if not p.name.endswith("flac-metadata"))

        def tags(path):
            return dict(vorbis_comments(path)[0])

        def audio_frames(path):
            data = path.read_bytes()
            return data[blocks(data)[1]:]

        self.assertEqual(tags(legacy)["TRACK"], "3")
        self.assertEqual(converted(), ["legacy.flac", "lossy.flac", "lossy.mp3", "other.flac", "tone.aif"])
        original = tags(destination / "legacy.flac")
        self.assertEqual((original["ALBUM ARTIST"], original["YEAR"]), ("Band", "1999"))
        self.assertEqual(original["REPLAYGAIN_TRACK_GAIN"], "+9.99 dB")

        self.assertEqual(converted("Sources.ExtraFormats=.aif", "Sources.LossySources=skip"),
                         ["legacy.flac", "other.flac", "tone.flac"])
        report = self.audit(self.destination("flac"))
        self.assertEqual(sorted(report["skippedAudio"]),
                         sorted(f"Legacy\\{name}" if os.name == "nt" else f"Legacy/{name}"
                                for name in ("lossy.m4a", "lossy.mp3")))
        self.assertEqual(self.flac_format(destination / "tone.flac"), (44100, 16, 2))

        converted("Tags.NormalizeKeys=true", "Tags.ReplayGain=strip", "Tags.EncoderTag=remove")
        normalized = tags(destination / "legacy.flac")
        self.assertEqual((normalized["TRACKNUMBER"], normalized["ALBUMARTIST"], normalized["DATE"],
                          normalized["TITLE"]), ("3", "Band", "1999", "Legacy"))
        self.assertFalse({"TRACK", "ALBUM ARTIST", "YEAR"} & normalized.keys())
        self.assertFalse([key for key in normalized if "REPLAYGAIN" in key.upper()])
        self.assertFalse([key for key in normalized if key.upper() == "ENCODER"])
        self.assertNotRegex(vorbis_comments(destination / "legacy.flac")[1], r"\d")

        converted("Tags.ReplayGain=track")
        measured = tags(destination / "legacy.flac")
        self.assertNotEqual(measured["REPLAYGAIN_TRACK_GAIN"], "+9.99 dB")
        self.assertIn("REPLAYGAIN_TRACK_PEAK", measured)
        self.assertEqual(self.audit(self.destination("flac"))["replayGain"], "track")

        converted()
        reencoded = audio_frames(destination / "legacy.flac")
        self.assertNotEqual(reencoded, audio_frames(legacy))

        converted("ExistingFlac=copy-matching")
        self.assertEqual((destination / "legacy.flac").read_bytes(), legacy.read_bytes())
        self.assertEqual(self.flac_format(destination / "other.flac"), (44100, 16, 2))

        converted("ExistingFlac=copy-matching", "Tags.NormalizeKeys=true", "Tags.ReplayGain=strip")
        edited = destination / "legacy.flac"
        self.assertEqual(audio_frames(edited), audio_frames(legacy))
        copied = tags(edited)
        self.assertEqual((copied["TRACKNUMBER"], copied["DATE"]), ("3", "1999"))
        self.assertFalse([key for key in copied if "REPLAYGAIN" in key])

        shutil.rmtree(self.output)
        result = self.convert("--flac-set", "Sources.ExtraFormats=.mp3", target="flac", success=False)
        self.assertIn("ExtraFormats", result.stdout + result.stderr)
        self.assertEqual({p: p.read_bytes() for p in album.iterdir()}, sources)

    def test_flac_cue_sheets_are_kept_embedded_or_split_into_tracks(self):
        album = self.source / "Image"
        album.mkdir()
        image = album / "image.flac"
        checked(ARGS.ffmpeg, "-v", "error", "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=44100:duration=9",
                "-ac", "2", "-sample_fmt", "s16", "-c:a", "flac", "-metadata", "ALBUM=Image Album",
                "-metadata", "REPLAYGAIN_TRACK_GAIN=-3.00 dB", "-metadata", "REPLAYGAIN_TRACK_PEAK=0.5", image)
        image.write_bytes(add_vorbis_comments(image.read_bytes(), ["CUESHEET=stale"]))
        cue_text = ('REM DATE 2001\nPERFORMER "Cue Artist"\nTITLE "Cue Album"\nFILE "IMAGE.flac" WAVE\n'
                    '  TRACK 01 AUDIO\n    TITLE "Intro"\n    INDEX 01 00:00:00\n'
                    '  TRACK 02 AUDIO\n    TITLE "Two/Parts"\n    PERFORMER "Guest"\n    INDEX 01 00:03:00\n'
                    '  TRACK 03 AUDIO\n    TITLE "Outro"\n    INDEX 01 00:06:37\n')
        cue = album / "image.cue"
        cue.write_bytes(cue_text.encode("utf-8"))
        sources = {p: p.read_bytes() for p in album.iterdir()}
        destination = self.destination("flac") / "Image"

        def names():
            return sorted(p.name for p in destination.iterdir() if not p.name.endswith("flac-metadata"))

        def convert(*arguments, **kwargs):
            if self.output.exists():
                shutil.rmtree(self.output)
            return self.convert(*arguments, target="flac", **kwargs)

        convert()
        self.assertEqual(names(), ["image.cue", "image.flac"])
        self.assertEqual(dict(vorbis_comments(destination / "image.flac")[0])["CUESHEET"], "stale")

        convert("--flac-set", "Cue=embed")
        self.assertEqual(names(), ["image.cue", "image.flac"])
        self.assertEqual(dict(vorbis_comments(destination / "image.flac")[0])["CUESHEET"], cue_text)
        self.assertEqual((destination / "image.cue").read_bytes(), cue.read_bytes())
        report = self.audit(self.destination("flac"))
        self.assertEqual((report["status"], report["embedCueSheets"], report["splitCueSheets"],
                          report["counts"]["embeddedCueSheets"]), ("completed", True, False, 1), report)
        resources = [item for entry in report["files"] for item in entry["resources"]]
        self.assertTrue(any(item["name"] == "cue-embedded" and not item["fatal"] for item in resources), resources)
        self.assertFalse(any(item["fatal"] for item in resources), resources)

        update = ["--update", "--flac-set", "Cue=embed"]
        result = self.convert(*update, target="flac")
        self.assertIn("Conversion started: 0 audio files", result.stdout)
        later = time.time() + 120
        os.utime(cue, (later, later))
        result = self.convert(*update, target="flac")
        self.assertRegex(result.stdout, r"Conversion started: 1 audio files")
        earlier = time.time() - 60
        os.utime(cue, (earlier, earlier))
        convert("--flac-set", "Cue=split", "--flac-set", "Tags.ReplayGain=album")
        expected = {"01 - Intro.flac": ("Intro", "1/3", "Cue Artist", 3.0),
                    "02 - TwoParts.flac": ("Two/Parts", "2/3", "Guest", 3.0 + 37 / 75),
                    "03 - Outro.flac": ("Outro", "3/3", "Cue Artist", 3.0 - 37 / 75)}
        self.assertEqual(names(), sorted(expected))
        for name, (title, track, artist, duration) in expected.items():
            probe = self.probe(destination / name)
            tags = {k.upper(): v for k, v in probe["format"]["tags"].items()}
            self.assertEqual((tags["TITLE"], tags["TRACK"], tags["ARTIST"], tags["ALBUM"]),
                             (title, track, artist, "Cue Album"), name)
            self.assertIn("REPLAYGAIN_ALBUM_GAIN", tags)
            self.assertNotEqual(tags["REPLAYGAIN_TRACK_GAIN"], "-3.00 dB")
            self.assertNotIn("CUESHEET", tags)
            self.assertAlmostEqual(float(probe["format"]["duration"]), duration, delta=0.1, msg=name)
        report = self.audit(self.destination("flac"))
        self.assertEqual((report["status"], report["splitCueSheets"], report["counts"]["splitCueImages"]),
                         ("completed", True, 1), report)
        self.assertTrue(any(item["name"] == "cue-split" for entry in report["files"] for item in entry["resources"]))

        convert("--flac-set", "Cue=split")
        for name in expected:
            tags = {k.upper() for k in self.probe(destination / name)["format"]["tags"]}
            self.assertFalse({key for key in tags if "TRACK_GAIN" in key or "TRACK_PEAK" in key}, (name, tags))

        result = self.convert("--update", "--flac-set", "Cue=split", target="flac")
        self.assertIn("Conversion started: 0 audio files", result.stdout)

        convert("--split-cue")
        self.assertEqual(names(), sorted(expected))
        convert("--no-split-cue", "--flac-set", "Cue=split")
        self.assertEqual(names(), ["image.cue", "image.flac"])
        self.assertEqual({p: p.read_bytes() for p in album.iterdir()}, sources)

    def test_flac_artwork_options_resize_filter_and_add_folder_art(self):
        large_path = self.work / "large.jpg"
        checked(ARGS.ffmpeg, "-v", "error", "-f", "lavfi", "-i", "testsrc=size=1600x1200", "-frames:v", "1",
                "-pix_fmt", "yuvj420p", large_path)
        large = large_path.read_bytes()
        album = self.source / "Art"
        album.mkdir()
        for name in ("pictured.flac", "bare.flac"):
            checked(ARGS.ffmpeg, "-v", "error", "-f", "lavfi", "-i",
                    "sine=frequency=997:sample_rate=44100:duration=1", "-ac", "2", "-sample_fmt", "s16",
                    "-c:a", "flac", album / name)
        self.with_pictures(album / "pictured.flac", [picture(large, 3, "Front", b"image/jpeg", (1600, 1200, 24)),
                                                     picture(self.image, 4, "Back")])
        (album / "cover.png").write_bytes(self.image)
        sources = {p: p.read_bytes() for p in album.iterdir()}
        destination = self.destination("flac") / "Art"

        def convert(*flac_set):
            if self.output.exists():
                shutil.rmtree(self.output)
            self.convert(*[item for setting in flac_set for item in ("--flac-set", setting)], target="flac")
            report = self.audit(self.destination("flac"))
            self.assertEqual(report["status"], "completed", report)
            self.assertFalse(any(item["fatal"] for entry in report["files"] for item in entry["resources"]), report)
            return report

        def sizes(name):
            return sorted((s["width"], s["height"]) for s in self.probe(destination / name)["streams"]
                          if s.get("disposition", {}).get("attached_pic"))

        convert()
        self.assertEqual(self.picture_payloads(destination / "pictured.flac"), [large, self.image])
        self.assertEqual(self.picture_payloads(destination / "bare.flac"), [])

        report = convert("Artwork.MaxSize=500")
        self.assertEqual(sizes("pictured.flac"), sorted([png_descriptor(self.image)[:2], (500, 375)]))
        self.assertIn(self.image, self.picture_payloads(destination / "pictured.flac"))
        self.assertNotIn(large, self.picture_payloads(destination / "pictured.flac"))
        resources = next(entry for entry in report["files"] if entry["source"].endswith("pictured.flac"))["resources"]
        self.assertTrue(any(item["resource"] == "picture-payload" and item["status"] == "Normalized" and
                            "resized" in item["detail"] for item in resources), resources)

        convert("Artwork.FrontCoverOnly=true")
        self.assertEqual(self.picture_payloads(destination / "pictured.flac"), [large])

        convert("Artwork.FrontCoverOnly=true", "Artwork.MaxSize=500")
        self.assertEqual(sizes("pictured.flac"), [(500, 375)])

        convert("Artwork.EmbedFolderArt=true")
        self.assertEqual(self.picture_payloads(destination / "bare.flac"), [self.image])
        self.assertEqual(self.picture_payloads(destination / "pictured.flac"), [large, self.image])
        self.assertEqual(self.flac_format(destination / "bare.flac"), (44100, 16, 2))

        self.assertEqual({p: p.read_bytes() for p in album.iterdir()}, sources)

    def with_pictures(self, path, pictures):
        data = path.read_bytes()
        metadata, offset = blocks(data)
        metadata = [(kind, payload) for kind, payload in metadata if kind != 6]
        metadata += [(6, payload) for payload in pictures]
        path.write_bytes(b"fLaC" + b"".join(
            bytes([kind | (128 if index == len(metadata) - 1 else 0)]) +
            len(payload).to_bytes(3, "big") + payload
            for index, (kind, payload) in enumerate(metadata)) + data[offset:])

    def picture_payloads(self, path):
        info = self.probe(path)
        payloads = []
        for stream in info["streams"]:
            if stream.get("disposition", {}).get("attached_pic"):
                result = subprocess.run([str(ARGS.ffmpeg), "-v", "error", "-i", str(path), "-map",
                                         f"0:{stream['index']}", "-c", "copy", "-f", "image2pipe", "-"],
                                        capture_output=True)
                self.assertEqual(result.returncode, 0, result.stderr)
                payloads.append(result.stdout)
        return payloads

    def test_convert_playlists_list_converted_tracks_per_folder(self):
        album = self.source / "Album Ä"
        album.mkdir()
        for name in ("b track.flac", "a track.flac"):
            (album / name).write_bytes(self.fixture.read_bytes())
        (album / "corrupt.flac").write_bytes(self.fixture.read_bytes()[:50])
        sources = {p: p.read_bytes() for p in album.iterdir()}
        self.convert("--playlists", "--continue-on-error", success=False)
        destination = self.destination()
        playlist = destination / "Album Ä" / "Album Ä.m3u8"
        self.assertEqual(playlist.read_text(encoding="utf-8"), "#EXTM3U\na track.mp3\nb track.mp3\n")
        root_playlist = destination / f"{destination.name}.m3u8"
        self.assertEqual(root_playlist.read_text(encoding="utf-8"), f"#EXTM3U\n{self.mp3().name}\n")
        report = self.audit(destination)
        self.assertTrue(report["playlists"])
        self.assertEqual(report["counts"]["plannedPlaylists"], 2)
        self.assertEqual(report["counts"]["installedPlaylists"], 2)
        self.assertEqual(report["counts"]["installedCompanions"], 0)
        self.assertEqual({p: p.read_bytes() for p in album.iterdir()}, sources)

        (album / "corrupt.flac").write_bytes(self.fixture.read_bytes())
        self.convert("--update", "--playlists")
        self.assertEqual(playlist.read_text(encoding="utf-8"),
                         "#EXTM3U\na track.mp3\nb track.mp3\ncorrupt.mp3\n")
        report = self.audit(destination)
        self.assertEqual(report["counts"]["upToDatePlaylists"], 1)
        self.assertEqual(report["counts"]["installedPlaylists"], 1)

        stamp = playlist.stat().st_mtime_ns
        result = run(ARGS.converter, "convert", self.source, "--output-dir", self.output, "--config", self.config,
                     "--to", "mp3", "--update", "--playlists",
                     env=dict(os.environ, LOCALAPPDATA=str(self.work / "local-app-data")))
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("Update: all 6 destinations are up to date", result.stdout)
        self.assertEqual(playlist.stat().st_mtime_ns, stamp)

    def test_menu_offers_update_when_existing_destinations_block(self):
        libraries = [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}]
        self.assertEqual(self.legacy(libraries, MENU_CONVERT_FLAC + "RUN\n").returncode, 0)
        added = self.source / "added.flac"
        added.write_bytes(self.fixture.read_bytes())
        declined = self.legacy(libraries, MENU_CONVERT_FLAC + "\n")
        self.assertNotEqual(declined.returncode, 0)
        self.assertIn("Type UPDATE", declined.stdout)
        self.assertFalse((self.output / "normalized-flac" / "Library" / "added.flac").exists())
        accepted = self.legacy(libraries, MENU_CONVERT_FLAC + "UPDATE\nRUN\n")
        self.assertEqual(accepted.returncode, 0, accepted.stdout + accepted.stderr)
        self.assertIn("up to date (kept): 1 files", accepted.stdout)
        self.assertTrue((self.output / "normalized-flac" / "Library" / "added.flac").is_file())
        self.assertEqual(hashlib.sha256(self.track.read_bytes()).digest(), self.original_hash)

    def test_manual_mp3_quality_and_explicit_overwrite_reuse_metadata_policy(self):
        libraries = [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}]
        (self.source / "cover.png").write_bytes(self.image)
        result = self.legacy(libraries)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        target = self.output / "converted-mp3" / "Library" / self.mp3().name
        high_size = target.stat().st_size
        (self.source / "cover.png").write_bytes(b"updated companion")
        result = self.legacy(libraries, "1\n2\n9\nNO\nNO\nRUN\n")
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(target.stat().st_size, high_size)
        result = self.legacy(libraries, "1\n2\n9\nno\nyes\nRUN\n")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("Quality: LAME VBR 9", result.stdout)
        self.assertIn("Overwrite: enabled", result.stdout)
        self.assertLess(target.stat().st_size, high_size)
        self.assertEqual(Path(str(target) + ".flac-metadata").read_bytes(), self.prefix)
        self.assertEqual((target.parent / "cover.png").read_bytes(), b"updated companion")
        self.assertEqual(sum(name == b"APIC" for name, _ in id3_frames(target.read_bytes())), 2)
        self.assertEqual(hashlib.sha256(self.track.read_bytes()).digest(), self.original_hash)
        self.assert_summary(result, "Completed", 1, "audio files", copied=1)

    def test_manual_mp3_multichannel_requires_explicit_downmix(self):
        self.track.unlink()
        checked(ARGS.ffmpeg, "-v", "error", "-f", "lavfi", "-i",
                "anullsrc=channel_layout=5.1:sample_rate=48000", "-t", "0.4",
                "-c:a", "flac", self.track)
        self.original_hash = hashlib.sha256(self.track.read_bytes()).digest()
        libraries = [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}]
        result = self.legacy(libraries)
        self.assertNotEqual(result.returncode, 0)
        target = self.output / "converted-mp3" / "Library" / self.mp3().name
        self.assertFalse(target.exists())
        result = self.legacy(libraries, "1\n2\n\nYES\n\nRUN\n")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("multichannel stereo downmix enabled", result.stdout)
        self.assertEqual(self.probe(target)["streams"][0]["channels"], 2)
        self.assertEqual(hashlib.sha256(self.track.read_bytes()).digest(), self.original_hash)

    def test_manual_mp3_setting_validation_retries_without_silent_defaults(self):
        result = self.legacy(
            [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}],
            "1\n2\n10\n-1\n1x\n \t9 \t\nmaybe\nNO\nmaybe\nNO\nRUN\n")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(result.stdout.count("Invalid quality."), 3)
        self.assertEqual(result.stdout.count("Invalid selection. Enter YES or NO."), 2)
        self.assertIn("Quality: LAME VBR 9", result.stdout)
        self.assertIn("Overwrite: disabled", result.stdout)
        self.assertEqual(result.stdout.count("Type RUN to run"), 1)

    def test_manual_mp3_overwrite_does_not_allow_duplicate_destinations(self):
        (self.source / (self.mp3().name + ".flac-metadata")).write_bytes(b"companion collision")
        result = self.legacy(
            [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}],
            "1\n2\n\n\nYES\nRUN\n")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("Overwrite: enabled", result.stdout)
        self.assertNotIn("COLLISION:", result.stdout)
        self.assertIn("COLLISION:", self.session_log(result))
        self.assertFalse(self.output.exists())
        self.assertNotIn("Type RUN to run", result.stdout)
        self.assertEqual(hashlib.sha256(self.track.read_bytes()).digest(), self.original_hash)

    def test_manual_mp3_settings_back_exit_eof_never_start_conversion(self):
        libraries = [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}]
        for answers in ("", "9\n", "9\nYES\n", "9\nYES\nYES\n"):
            for response in ("EXIT\n", "", "BACK\n0\n"):
                result = self.legacy(libraries, "1\n2\n" + answers + response)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertFalse(self.output.exists())
                self.assertNotIn("Completion summary:", result.stdout)
                self.assertEqual(hashlib.sha256(self.track.read_bytes()).digest(), self.original_hash)
        result = self.legacy(libraries, "1\n2\n9\nBACK\n" + MENU_CONVERT_MP3 + "RUN\n")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("Quality: LAME VBR 0", result.stdout)
        self.assertIn("Overwrite: disabled", result.stdout)

    @unittest.skipUnless(os.name == "nt", "Windows deny-delete scan installation failure")
    def test_scan_partial_completion_counts_installed_json_only(self):
        album = self.source / "album"
        album.mkdir()
        (album / "one.flac").write_bytes(self.fixture.read_bytes())
        second = self.work / "second"
        (second / "album").mkdir(parents=True)
        (second / "album" / "two.flac").write_bytes(self.fixture.read_bytes())
        libraries = [
            {"isActive": True, "mediaPath": str(self.source), "mediaName": "First"},
            {"isActive": True, "mediaPath": str(second), "mediaName": "Second"}]
        result = self.legacy(libraries, "2\nJSON\n\nRUN\n")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        [second_json] = self.catalog_artifacts(libraries[1]).glob("media_out_*.json")
        before = second_json.read_bytes()
        with deny_delete(second_json):
            result = self.legacy(libraries, "2\nJSON\n\nRUN\n")
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assert_summary(result, "Partially completed", 2, "libraries cataloged", failed=1)
        self.assertEqual(second_json.read_bytes(), before)
        self.assertTrue(any(self.catalog_artifacts(libraries[0]).glob("media_out_*.json")))

    def test_manual_duplicates_use_committed_catalog_after_json_changes(self):
        first_album = self.source / "album"
        first_album.mkdir()
        for index in range(2):
            (first_album / f"{index}.flac").write_bytes(self.fixture.read_bytes())
        second = self.work / "second"
        for count in (3, 4):
            album = second / f"album-{count}"
            album.mkdir(parents=True)
            for index in range(count):
                (album / f"{index}.flac").write_bytes(self.fixture.read_bytes())
        libraries = [
            {"isActive": True, "mediaPath": str(self.source), "mediaName": "First"},
            {"isActive": True, "mediaPath": str(second), "mediaName": "Second"}]
        settings = {"AlbumsSplitThreshold": 1}
        if os.name == "nt":
            settings["OutDirectory"] = "\\\\?\\" + str(self.output)
        scanned = self.legacy(libraries, "2\nJSON\n\nRUN\n", **settings)
        self.assertEqual(scanned.returncode, 0, scanned.stdout + scanned.stderr)
        original_outputs = {path: path.read_bytes()
                            for path in self.output.rglob("*") if path.is_file()}
        original_database = self.catalog_database.read_bytes()

        result = self.legacy(libraries, "3\nALL\nRUN\nRUN\n", **settings)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("Found 0 duplicate album pair(s)", result.stdout)
        self.assertIn("Selected collections: First, Second", result.stdout)
        self.assertEqual({path: path.read_bytes()
                          for path in self.output.rglob("*") if path.is_file()},
                         original_outputs)
        self.assertEqual(self.catalog_database.read_bytes(), original_database)

        for library in libraries:
            name = library["mediaName"]
            directory = self.catalog_artifacts(library)
            batch = sorted(directory.glob("media_out_*.json"))[-1]
            original = batch.read_bytes()
            for change in ("missing", "modified"):
                with self.subTest(library=name, change=change):
                    if change == "missing":
                        batch.unlink()
                    else:
                        batch.write_bytes(original + b"\n")
                    try:
                        result = self.legacy(libraries, "3\nALL\nRUN\nRUN\n", **settings)
                        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                        self.assertIn("Selected collections: First, Second", result.stdout)
                        self.assertIn("Source: shared SQLite catalog", result.stdout)
                        self.assertNotIn(" - invalid", result.stdout)
                        self.assertEqual(self.catalog_database.read_bytes(), original_database)
                    finally:
                        if not batch.exists() or change == "modified":
                            batch.write_bytes(original)

    def test_catalog_uses_default_name_for_unnamed_libraries(self):
        album = self.source / "album"
        album.mkdir()
        (album / "one.flac").write_bytes(self.fixture.read_bytes())
        for index, name in enumerate((None, "")):
            with self.subTest(name=name):
                library = {"isActive": True, "mediaPath": str(self.source)}
                if name is not None:
                    library["mediaName"] = name
                database = self.work / f"shared-catalog-{index}" / "catalog.sqlite"
                config = self.configure_menu_libraries(
                    [library], Catalog={"DatabasePath": str(database)})
                result = run(ARGS.converter, "catalog", library["LibraryId"],
                             "--output-dir", self.output, "--config", config)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                database_path = Path("\\\\?\\" + str(database)) if os.name == "nt" else database
                self.assertTrue(database_path.is_file())
                with closing(sqlite3.connect(database_path)) as connection:
                    self.assertEqual(connection.execute("PRAGMA user_version").fetchone()[0], 3)
                    self.assertEqual(connection.execute(
                        "SELECT library_uid,name FROM libraries").fetchone(),
                        (library["LibraryId"], self.source.name))
                    self.assertEqual(connection.execute(
                        "SELECT COUNT(*) FROM current_files").fetchone()[0], 2)

    @unittest.skipUnless(os.name == "nt", "Windows long-path catalog database publication")
    def test_catalog_supports_long_database_path(self):
        library = {"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}
        database = self.work / "long-db" / ("a" * 90) / ("b" * 90) / "catalog.sqlite"
        config = self.configure_menu_libraries([library], Catalog={"DatabasePath": str(database)})
        result = run(ARGS.converter, "catalog", library["LibraryId"],
                     "--output-dir", self.output, "--config", config)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        database_path = Path("\\\\?\\" + str(database)) if os.name == "nt" else database
        self.assertTrue(database_path.is_file())
        with closing(sqlite3.connect(database_path)) as connection:
            self.assertEqual(connection.execute("PRAGMA user_version").fetchone()[0], 3)
            self.assertEqual(connection.execute("SELECT COUNT(*) FROM current_files").fetchone()[0], 1)

    def test_catalog_refuses_incompatible_database_without_mutation(self):
        library = {"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}
        config = self.configure_menu_libraries([library])
        self.catalog_database.parent.mkdir(parents=True, exist_ok=True)
        with closing(sqlite3.connect(self.catalog_database)) as connection:
            connection.execute("CREATE TABLE old_catalog (value TEXT)")
            connection.execute("PRAGMA user_version=1")
        before = self.catalog_database.read_bytes()
        result = run(ARGS.converter, "catalog", library["LibraryId"],
                     "--output-dir", self.output, "--config", config)
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("unsupported schema version", result.stdout + result.stderr)
        self.assertEqual(self.catalog_database.read_bytes(), before)
        self.assertFalse(self.output.exists())

    def test_duplicates_rejects_json_directory_input(self):
        json_directory = self.work / "legacy-duplicates"
        json_directory.mkdir()
        report = self.work / "legacy-report.json"

        result = run(ARGS.converter, "duplicates", json_directory, "--report", report)

        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertFalse(report.exists())

    def test_manual_scan_matches_explicit_scan_across_batches(self):
        for name in ("a", "b", "c"):
            album = self.source / name
            album.mkdir()
            (album / "one.flac").write_bytes(self.fixture.read_bytes())
        libraries = [{"isActive": True, "mediaPath": str(self.source), "mediaName": self.source.name}]
        for asynchronous in (False, True):
            result = self.legacy(libraries, "2\nJSON\n\nRUN\n", AlbumsSplitThreshold=2,
                                 UseAsyncFFmpegCalls=asynchronous)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertEqual(result.stdout.count("Discovering folders and collecting tracks..."), 1)
            menu_files = sorted(self.catalog_artifacts(libraries[0]).glob("media_out_*.json"))
            self.assertEqual(len(menu_files), 2)
            expected = [json.loads(path.read_text(encoding="utf-8")) for path in menu_files]
            explicit_output = self.work / "explicit"
            result = run(ARGS.converter, "catalog", self.source, "--store", "json", "--output-dir", explicit_output,
                         "--config", self.menu_config_path)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            explicit_files = sorted(self.catalog_artifacts(libraries[0], output=explicit_output).glob("media_out_*.json"))
            actual = [json.loads(path.read_text(encoding="utf-8")) for path in explicit_files]
            for batches in (expected, actual):
                for batch in batches:
                    for album in batch:
                        album.pop("Scan Manifest ID", None)
                        for track in album["Tracks"]:
                            track["file"].pop("modifiedUtc", None)
            self.assertEqual(actual, expected)

    def test_taglib_scan_treats_shell_metacharacters_as_filename_data(self):
        album = self.source / "album"
        album.mkdir()
        marker = self.work / "ffprobe-shell-marker"
        if os.name == "nt":
            variable = "AFC_SCAN_REVIEW_MARKER"
            environment = os.environ.copy()
            environment[variable] = "expanded"
            filename = f"track%{variable}%.flac"
        else:
            environment = os.environ.copy()
            filename = "track$(touch ffprobe-shell-marker).flac"
        (album / filename).write_bytes(self.fixture.read_bytes())

        config = json.loads(self.config.read_text(encoding="utf-8"))
        config.update({"UseFFmpegLibraryAPI": False, "UseAsyncFFmpegCalls": False})
        config_path = self.work / "ffprobe-config.json"
        config_path.write_text(json.dumps(config), encoding="utf-8")
        result = run(ARGS.converter, "catalog", "--store", "json", self.source, "--output-dir", self.output,
                     "--config", config_path, cwd=self.work, env=environment)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        output = self.catalog_export_for_source(self.source)
        data = json.loads(output.read_text(encoding="utf-8"))
        tracks = [track for album in data for track in album["Tracks"]]
        track = next(track for track in tracks
                     if Path(track["file"]["relativePath"]).name == filename)
        self.assertEqual(track["tags"]["title"], ["Title \u97f3\u697d"])
        if os.name != "nt":
            self.assertFalse(marker.exists(), "Filename was interpreted as shell syntax")

    def test_async_taglib_scan_retains_catalog_properties(self):
        album = self.source / "album"
        album.mkdir()
        (album / "track.flac").write_bytes(self.fixture.read_bytes())

        config = json.loads(self.config.read_text(encoding="utf-8"))
        config.update({"UseFFmpegLibraryAPI": False, "UseAsyncFFmpegCalls": True})
        config_path = self.work / "async-ffprobe-config.json"
        config_path.write_text(json.dumps(config), encoding="utf-8")
        result = run(ARGS.converter, "catalog", "--store", "json", self.source, "--output-dir", self.output,
                     "--config", config_path)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

        output = self.catalog_export_for_source(self.source)
        data = json.loads(output.read_text(encoding="utf-8"))
        track = next(track for album in data for track in album["Tracks"]
                     if Path(track["file"]["relativePath"]).name == "track.flac")
        self.assertEqual(track["technical"]["sampleRateHz"], 48000)
        self.assertEqual(track["technical"]["channels"], 2)
        self.assertEqual(track["support"]["chapters"], "supported")

    def test_incremental_scan_reuses_matching_records_and_full_rescan_bypasses_cache(self):
        self.track.unlink()
        album = self.source / "album"
        album.mkdir()
        track = album / "cached.flac"
        track.write_bytes(self.fixture.read_bytes())

        first = run(ARGS.converter, "catalog", "--store", "json", self.source, "--output-dir", self.output,
                    "--config", self.config)
        self.assertEqual(first.returncode, 0, first.stdout + first.stderr)
        second = run(ARGS.converter, "catalog", "--store", "json", self.source, "--output-dir", self.output,
                     "--config", self.config, "--log-level", "debug")
        self.assertEqual(second.returncode, 0, second.stdout + second.stderr)
        log_path = Path(next(line.split("Session log: ", 1)[1]
                             for line in second.stdout.splitlines() if "Session log: " in line))
        self.assertIn("Reused 1 unchanged metadata record(s)", log_path.read_text(encoding="utf-8"))

        stat = track.stat()
        os.utime(track, ns=(stat.st_atime_ns, stat.st_mtime_ns + 5_000_000_000))
        changed = run(ARGS.converter, "catalog", "--store", "json", self.source, "--output-dir", self.output,
                      "--config", self.config, "--log-level", "debug")
        self.assertEqual(changed.returncode, 0, changed.stdout + changed.stderr)
        log_path = Path(next(line.split("Session log: ", 1)[1]
                             for line in changed.stdout.splitlines() if "Session log: " in line))
        self.assertNotIn("Reused 1 unchanged metadata record(s)", log_path.read_text(encoding="utf-8"))

        full = run(ARGS.converter, "catalog", "--store", "json", self.source, "--output-dir", self.output,
                   "--config", self.config, "--full-rescan")
        self.assertEqual(full.returncode, 0, full.stdout + full.stderr)
        self.assertNotIn("Incremental scan cache contains", full.stdout + full.stderr)

    def test_metadata_scan_worker_limit_handles_thousand_track_album(self):
        self.track.unlink()
        album = self.source / "album"
        album.mkdir()
        fixture_bytes = self.fixture.read_bytes()
        for index in range(1000):
            (album / f"track-{index:04d}.flac").write_bytes(fixture_bytes)

        config = json.loads(self.config.read_text(encoding="utf-8"))
        config.update({"UseAsyncFFmpegCalls": True, "MetadataScanMaxThreads": 2})
        config_path = self.work / "bounded-metadata-config.json"
        config_path.write_text(json.dumps(config), encoding="utf-8")
        result = run(ARGS.converter, "catalog", "--store", "json", self.source, "--output-dir", self.output,
                     "--config", config_path)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

        output = self.catalog_export_for_source(self.source)
        data = json.loads(output.read_text(encoding="utf-8"))
        self.assertEqual(len(data[0]["Tracks"]), 1000)

    def test_analysis_settings_invalidate_incremental_measurements(self):
        self.track.unlink()
        album = self.source / "album"
        album.mkdir()
        track = album / "analysis.flac"
        original = self.fixture.read_bytes()
        track.write_bytes(original)
        settings = json.loads(self.config.read_text(encoding="utf-8"))
        settings["Tools"] = {"FFmpeg": {"Analysis": {"TruePeak": True, "SilenceThresholdDbfs": -60}}}

        def scan():
            self.config.write_text(json.dumps(settings), encoding="utf-8")
            result = run(ARGS.converter, "catalog", "--store", "json", self.source, "--output-dir", self.output,
                         "--config", self.config, "--profile", "analyze", "--log-level", "debug")
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            log_path = Path(next(line.split("Session log: ", 1)[1]
                                 for line in result.stdout.splitlines() if "Session log: " in line))
            catalog = self.catalog_export_for_source(self.source)
            data = json.loads(catalog.read_text(encoding="utf-8"))
            return data[0]["Tracks"][0]["audioAnalysis"]["measurements"], log_path.read_text(encoding="utf-8")

        first, _ = scan()
        self.assertIn("truePeakDbtp", first)
        _, reused = scan()
        self.assertIn("Reused 1 unchanged metadata record(s)", reused)
        settings["Tools"]["FFmpeg"]["Analysis"] = {"TruePeak": False, "SilenceThresholdDbfs": 0}
        changed, reread = scan()
        self.assertNotIn("Reused 1 unchanged metadata record(s)", reread)
        self.assertNotIn("truePeakDbtp", changed)
        self.assertEqual(changed["truePeakEnabled"], 0)
        self.assertEqual(changed["silenceThresholdDbfs"], 0)
        self.assertGreater(changed["leadingSilenceSeconds"], first["leadingSilenceSeconds"] + 1)
        _, reused = scan()
        self.assertIn("Reused 1 unchanged metadata record(s)", reused)
        self.assertEqual(track.read_bytes(), original)

    def test_metadata_scan_rejects_negative_worker_limit(self):
        for name, value in (("negative", -1), ("string", "two")):
            with self.subTest(value=value):
                config = json.loads(self.config.read_text(encoding="utf-8"))
                config["MetadataScanMaxThreads"] = value
                config_path = self.work / f"invalid-metadata-config-{name}.json"
                config_path.write_text(json.dumps(config), encoding="utf-8")

                result = run(ARGS.converter, "catalog", "--store", "json", self.source, "--output-dir", self.output,
                             "--config", config_path)
                self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertIn("MetadataScanMaxThreads", result.stdout + result.stderr)

    def test_incomplete_scan_preserves_previous_json_and_accepts_uppercase_extension(self):
        album = self.source / "album"
        album.mkdir()
        track = album / "track.FLAC"
        track.write_bytes(self.fixture.read_bytes())
        config = json.loads(self.config.read_text(encoding="utf-8"))
        config.update({"UseFFmpegLibraryAPI": False, "UseAsyncFFmpegCalls": False})
        config_path = self.work / "incomplete-scan-config.json"
        config_path.write_text(json.dumps(config), encoding="utf-8")

        result = run(ARGS.converter, "catalog", "--store", "json", self.source, "--output-dir", self.output,
                     "--config", config_path)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        output = self.catalog_export_for_source(self.source)
        previous = output.read_bytes()
        data = json.loads(previous)
        self.assertEqual(len(data[0]["Tracks"]), 1)

        track.write_bytes(b"")
        result = run(ARGS.converter, "catalog", "--store", "json", self.source, "--output-dir", self.output,
                     "--config", config_path)
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(output.read_bytes(), previous)

    def test_catalog_continue_on_error_keeps_previous_records_and_records_failures(self):
        album = self.source / "album"
        album.mkdir()
        good = album / "good.flac"
        bad = album / "bad.flac"
        good.write_bytes(self.fixture.read_bytes())
        bad.write_bytes(self.fixture.read_bytes())
        config = json.loads(self.config.read_text(encoding="utf-8"))
        config.update({"UseFFmpegLibraryAPI": False, "UseAsyncFFmpegCalls": False})
        config_path = self.work / "error-policy-config.json"
        config_path.write_text(json.dumps(config), encoding="utf-8")
        env = self.job_environment()

        def catalog(*extra):
            return run(ARGS.converter, "catalog", self.source, "--output-dir", self.output,
                       "--config", config_path, *extra, env=env)

        def failures():
            with closing(sqlite3.connect(self.catalog_database)) as connection:
                if not connection.execute(
                        "SELECT 1 FROM sqlite_schema WHERE name='catalog_failures'").fetchone():
                    return []
                return connection.execute(
                    "SELECT relative_path, attempts FROM catalog_failures ORDER BY relative_path").fetchall()

        def current_files():
            with closing(sqlite3.connect(self.catalog_database)) as connection:
                return connection.execute("SELECT COUNT(*) FROM current_files").fetchone()[0]

        result = catalog()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        files_before = current_files()
        bad.write_bytes(b"")

        strict = catalog()
        self.assertNotEqual(strict.returncode, 0, strict.stdout + strict.stderr)
        self.assertEqual(failures(), [])

        tolerant = catalog("--continue-on-error")
        self.assertNotEqual(tolerant.returncode, 0, tolerant.stdout + tolerant.stderr)
        self.assertIn("committed with errors", tolerant.stdout + tolerant.stderr)
        self.assertEqual(failures(), [("album/bad.flac", 1)])
        self.assertEqual(current_files(), files_before, "the failed track keeps its previous record")

        limited = catalog("--continue-on-error", "--max-errors", "1")
        self.assertEqual(limited.returncode, 3, limited.stdout + limited.stderr)
        [record] = self.job_records(env)
        self.assertEqual((record["status"], record["pauseReason"]), ("paused", "error-limit"), record)
        self.assertEqual(failures(), [("album/bad.flac", 1)], "a paused run publishes nothing")
        dismissed = run(ARGS.converter, "jobs", "dismiss", record["jobId"], env=env)
        self.assertEqual(dismissed.returncode, 0, dismissed.stdout + dismissed.stderr)

        bad.write_bytes(self.fixture.read_bytes())
        retried = catalog("--continue-on-error")
        self.assertEqual(retried.returncode, 0, retried.stdout + retried.stderr)
        self.assertEqual(failures(), [])

    def test_scan_retains_chapters_and_picture_descriptors(self):
        self.track.unlink()
        album = self.source / "album"
        album.mkdir()
        chapter_metadata = self.work / "chapters.txt"
        chapter_metadata.write_text(
            ";FFMETADATA1\n"
            "[CHAPTER]\nTIMEBASE=1/1000\nSTART=0\nEND=600\ntitle=First chapter\n"
            "[CHAPTER]\nTIMEBASE=1/1000\nSTART=600\nEND=1300\ntitle=Second chapter\n",
            encoding="utf-8")
        chapter_track = album / "chapters.flac"
        checked(ARGS.ffmpeg, "-y", "-v", "error", "-f", "lavfi", "-i",
                "sine=frequency=997:sample_rate=48000:duration=1.3", "-i", chapter_metadata,
                "-map", "0:a:0", "-map_metadata", "1", "-map_chapters", "1",
                "-c:a", "flac", "-f", "matroska", chapter_track)

        artwork_track = album / "artwork.flac"
        checked(ARGS.ffmpeg, "-y", "-v", "error", "-i", self.fixture, "-i",
                self.root / "image.png", "-map", "0:a:0", "-map", "1:v:0",
                "-c:a", "copy", "-c:v", "copy", "-disposition:v", "attached_pic", artwork_track)

        config = json.loads(self.config.read_text(encoding="utf-8"))
        config["UseFFmpegLibraryAPI"] = False
        config_path = self.work / "chapter-ffprobe-config.json"
        config_path.write_text(json.dumps(config), encoding="utf-8")
        result = run(ARGS.converter, "catalog", "--store", "json", self.source, "--output-dir", self.output,
                     "--config", config_path)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        output = self.catalog_export_for_source(self.source)
        data = json.loads(output.read_text(encoding="utf-8"))
        tracks = {Path(track["file"]["relativePath"]).name: track for track in data[0]["Tracks"]}
        self.assertEqual(len(tracks["chapters.flac"]["chapters"]), 2)
        self.assertEqual(
            tracks["chapters.flac"]["chapters"][0]["tags"]["title"],
            ["First chapter"])
        digest = hashlib.sha256((self.root / "image.png").read_bytes()).hexdigest()
        self.assertEqual([picture["sha256"] for picture in tracks["artwork.flac"]["pictures"]], [digest])
        with closing(sqlite3.connect(self.catalog_database)) as connection:
            self.assertEqual(connection.execute("SELECT sha256 FROM pictures").fetchall(), [(digest,)])

    def test_scan_sort_uses_album_artist_order(self):
        self.track.unlink()
        for folder, artist in (("a", "Zebra"), ("b", "Alpha"), ("c", "Beta")):
            album = self.source / folder
            album.mkdir()
            track = album / "one.flac"
            checked(ARGS.ffmpeg, "-y", "-v", "error", "-i", self.fixture, "-c", "copy",
                    "-metadata", f"album_artist={artist}", track)

        result = run(ARGS.converter, "catalog", "--store", "json", self.source, "--output-dir", self.output,
                     "--config", self.config)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        output = self.catalog_export_for_source(self.source)
        data = json.loads(output.read_text(encoding="utf-8"))
        artists = [album["Tracks"][0]["tags"]["albumArtists"][0] for album in data]
        self.assertEqual(artists, ["Alpha", "Beta", "Zebra"])

    def test_manual_flac_wav_conversion_retains_non_flac_source(self):
        wav = self.track.with_suffix(".wav")
        checked(ARGS.ffmpeg, "-v", "error", "-i", self.track, "-c:a", "pcm_s24le", wav)
        self.track.unlink()
        original = wav.read_bytes()
        result = self.legacy(
            [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}],
            MENU_CONVERT_FLAC + "RUN\n")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(wav.read_bytes(), original)
        target = self.output / "normalized-flac" / "Library" / self.track.name
        audio = self.probe(target)["streams"][0]
        self.assertEqual((audio["codec_name"], audio["sample_rate"], audio["bits_per_raw_sample"]),
                         ("flac", "44100", "16"))
        self.assertFalse(self.track.exists())
        self.assertFalse(Path(str(target) + ".flac-metadata").exists())
        audit = self.audit(target.parent)
        self.assertTrue(any(item["name"] == "comment" and item["status"] == "Normalized"
                            for item in audit["files"][0]["resources"]))

    def test_manual_flac_failure_preserves_original(self):
        self.track.write_bytes(self.fixture.read_bytes()[:50])
        before = self.track.read_bytes()
        result = self.legacy(
            [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Library"}],
            MENU_CONVERT_FLAC + "RUN\n")
        self.assertNotEqual(result.returncode, 0)
        self.assert_summary(result, "Failed", 0, "audio files", failed=1)
        self.assertEqual(self.track.read_bytes(), before)
        self.assertEqual(list(self.source.iterdir()), [self.track])
        failed = next((self.output / "normalized-flac").glob("ERROR_*_Library"))
        self.assertFalse((failed / self.track.name).exists())
        self.assertTrue((failed / ".conversion-in-progress").exists())
        self.assertEqual(json.loads((failed / "conversion-audit.json").read_text())["status"], "failed")

    def test_manual_mp3_rejects_unsafe_names_and_colliding_libraries(self):
        for names in ([".."], ["Same", "Same"]):
            libraries = [{"isActive": True, "mediaPath": str(self.source), "mediaName": name}
                         for name in names]
            result = self.legacy(libraries)
            self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertFalse(self.output.exists())

    def test_manual_repair_rejects_libraries_sharing_one_output(self):
        second = self.work / "second"
        second.mkdir()
        (second / "two.flac").write_bytes(self.fixture.read_bytes())
        libraries = [{"isActive": True, "mediaPath": str(self.source), "mediaName": "Same"},
                     {"isActive": True, "mediaPath": str(second), "mediaName": "Same"}]
        result = self.legacy(libraries, "4\n2\n\n\nRUN\n")
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("collides with another library's repair output", result.stdout + result.stderr)
        self.assertFalse((self.output / "repaired-metadata").exists())

    def test_menu_configuration_requires_paths_and_validates_libraries(self):
        settings = json.loads(self.config.read_text(encoding="utf-8"))
        settings.pop("Library", None)
        settings.pop("OutDirectory", None)
        settings["MediaDirectoryList"] = []
        result = subprocess.run([str(ARGS.converter)], input="0\n", cwd=self.work,
                                env=self.write_menu_config(settings), capture_output=True,
                                text=True, encoding="utf-8", errors="replace")
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("set OutDirectory and at least one active", result.stdout + result.stderr)

        settings["OutDirectory"] = str(self.output)
        test_library_id = "c0a80123-4567-489a-bcde-123456789abc"
        for library in ({"LibraryId": test_library_id, "isActive": True},
                        {"LibraryId": test_library_id, "isActive": True, "mediaPath": ""},
                        {"LibraryId": test_library_id, "isActive": True, "mediaPath": 5},
                        {"LibraryId": test_library_id, "isActive": "yes",
                         "mediaPath": str(self.source)}):
            with self.subTest(library=library):
                settings["MediaDirectoryList"] = [library]
                result = subprocess.run([str(ARGS.converter)], input="N\n", cwd=self.work,
                                        env=self.write_menu_config(settings), capture_output=True,
                                        text=True, encoding="utf-8", errors="replace")
                self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertIn("Failed to load configuration file", result.stdout + result.stderr)
        settings["MediaDirectoryList"] = [{
            "LibraryId": test_library_id, "isActive": False, "mediaPath": str(self.source)}]
        result = subprocess.run([str(ARGS.converter)], input="0\n", cwd=self.work,
                                env=self.write_menu_config(settings), capture_output=True,
                                text=True, encoding="utf-8", errors="replace")
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("at least one active", result.stdout + result.stderr)

    def test_manual_mp3_default_library_name_and_no_active_libraries(self):
        result = self.legacy([{"isActive": False, "mediaPath": str(self.source)}])
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse(self.output.exists())
        result = self.legacy([{"isActive": True, "mediaPath": str(self.source)}])
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertTrue((self.output / "converted-mp3" / self.source.name / self.mp3().name).exists())

    def test_multichannel_requires_explicit_downmix(self):
        self.track.unlink()
        checked(ARGS.ffmpeg, "-v", "error", "-f", "lavfi", "-i",
                "anullsrc=channel_layout=5.1:sample_rate=48000", "-t", "0.4",
                "-c:a", "flac", self.track)
        self.original_hash = hashlib.sha256(self.track.read_bytes()).digest()
        self.convert(success=False)
        self.assertFalse(self.mp3().exists())
        result = self.convert("--downmix-to-stereo")
        self.assertIn("downmixing", result.stdout + result.stderr)
        audio = self.probe(self.mp3())["streams"][0]
        self.assertEqual(audio["channels"], 2)

    def test_rates_mono_silence_and_short_audio(self):
        for rate in (44100, 48000, 96000):
            self.track.unlink()
            checked(ARGS.ffmpeg, "-v", "error", "-f", "lavfi", "-i",
                    f"anullsrc=channel_layout=mono:sample_rate={rate}", "-t", "0.02",
                    "-c:a", "flac", self.track)
            self.original_hash = hashlib.sha256(self.track.read_bytes()).digest()
            self.convert("--overwrite")
            audio = self.probe(self.mp3())["streams"][0]
            self.assertEqual(audio["sample_rate"], str(44100 if rate == 44100 else 48000))
            self.assertEqual(audio["channels"], 1)

    def test_below_cd_and_corrupt_input(self):
        self.track.unlink()
        checked(ARGS.ffmpeg, "-v", "error", "-f", "lavfi", "-i",
                "sine=sample_rate=22050:duration=0.1", "-c:a", "flac", self.track)
        self.original_hash = hashlib.sha256(self.track.read_bytes()).digest()
        self.convert(success=False)
        self.track.write_bytes(self.fixture.read_bytes()[:50])
        self.original_hash = hashlib.sha256(self.track.read_bytes()).digest()
        self.convert(success=False)
        self.assertFalse(self.mp3().exists())

    def test_missing_encoder_process(self):
        broken = self.work / "broken.json"
        broken.write_text(json.dumps({"FLACSettings": {"ffmpeg_exe_name": str(self.work / "missing.exe")}}))
        result = run(ARGS.converter, "convert", self.source, "--output-dir", self.output,
                     "--config", broken, "--to", "mp3")
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse(self.mp3().exists())
        self.assertFalse(list(self.output.glob(".afc-convert-*")))
        self.assertEqual(hashlib.sha256(self.track.read_bytes()).digest(), self.original_hash)

    def test_non_encoder_override_is_rejected_before_conversion(self):
        config = self.work / "diagnostic.json"
        config.write_text(json.dumps({
            "FLACSettings": {"ffmpeg_exe_name": str(ARGS.ffprobe)},
            "MetadataSidecars": {"ConvertToMp3": "required"},
        }), encoding="utf-8")
        result = self.convert(config=config, success=False)
        log_path = Path(next(line.split("Session log: ", 1)[1]
                             for line in result.stdout.splitlines() if "Session log: " in line))
        diagnostic = log_path.read_text(encoding="utf-8")
        self.assertIn("not an FFmpeg encoder", diagnostic)
        self.assertIn("not an FFmpeg encoder", result.stdout + result.stderr)
        self.assertIn(str(ARGS.ffprobe), diagnostic)
        self.assertFalse(self.mp3().exists())

    def test_legacy_ffmpeg_name_selects_bundle(self):
        config = self.work / "path-executable.json"
        config.write_text(json.dumps({
            "FLACSettings": {"ffmpeg_exe_name": Path(ARGS.ffmpeg).name},
            "MetadataSidecars": {"ConvertToMp3": "required"},
        }), encoding="utf-8")
        env = os.environ.copy()
        env["PATH"] = str(Path(ARGS.ffmpeg).parent) + os.pathsep + env.get("PATH", "")
        result = run(ARGS.converter, "convert", self.source, "--output-dir", self.output,
                     "--config", config, "--to", "mp3", env=env)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("FFmpeg encoder (bundled)", result.stdout)
        self.assertTrue(self.mp3().is_file())
        self.assertEqual(hashlib.sha256(self.track.read_bytes()).digest(), self.original_hash)

    def test_taglib_debug_diagnostics_have_track_context(self):
        self.track.unlink()
        bare = self.work / "bare.mp3"
        checked(ARGS.ffmpeg, "-v", "error", "-f", "lavfi", "-i",
                "sine=frequency=997:sample_rate=44100:duration=0.2",
                "-c:a", "libmp3lame", "-id3v2_version", "0", bare)
        frame = b"TDAT\x00\x00\x00\x05\x00\x00\x00" + b"1704"
        tagged = b"ID3\x03\x00\x00\x00\x00\x00" + bytes([len(frame)]) + frame + bare.read_bytes()
        tracks = [self.source / "one.mp3", self.source / "two.mp3"]
        for track in tracks:
            track.write_bytes(tagged)
        result = run(ARGS.converter, "catalog", "--store", "json", self.source, "--output-dir", self.output,
                     "--config", self.config, "--log-level", "debug")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertNotIn("no longer supports the frame type TDAT", result.stdout + result.stderr)
        log_path = Path(next(line.split("Session log: ", 1)[1]
                             for line in result.stdout.splitlines() if "Session log: " in line))
        log = log_path.read_text(encoding="utf-8")
        for track in tracks:
            if ARGS.taglib_debug:
                self.assertTrue(any(f"TagLib [{track}]" in line and "frame type TDAT" in line
                                    for line in log.splitlines()), log)
            self.assertEqual(track.read_bytes(), tagged)

    def test_quality_validation_and_flac_default(self):
        self.convert("--mp3-quality", "10", success=False)
        self.convert("--mp3-quality", "0", success=False, target="flac")
        self.convert(target="flac")
        audio = self.probe(self.destination("flac") / self.name)["streams"][0]
        self.assertEqual((audio["codec_name"], audio["sample_rate"], audio["bits_per_raw_sample"]),
                         ("flac", "44100", "16"))

    def test_leading_id3_and_trailing_tags(self):
        leading = b"ID3\x04\x00\x00\x00\x00\x00\x00"
        ape = b"APETAGEX" + struct.pack("<IIII", 2000, 32, 0, 0) + bytes(8)
        id3v1 = b"TAG" + bytes(125)
        self.track.write_bytes(leading + self.fixture.read_bytes() + ape + id3v1)
        self.original_hash = hashlib.sha256(self.track.read_bytes()).digest()
        self.convert()
        self.assertEqual(Path(str(self.mp3()) + ".flac-metadata").read_bytes(),
                         leading + self.prefix + ape + id3v1)
        self.convert(target="flac")
        self.assertEqual(Path(str(self.destination("flac") / self.name) + ".flac-metadata").read_bytes(),
                         leading + self.prefix + ape + id3v1)

    def test_unsupported_picture_stays_in_sidecar(self):
        source = self.fixture.read_bytes()
        metadata, offset = blocks(source)
        metadata.append((6, picture(b"<svg/>", 0, "Unsupported artwork", b"image/svg+xml")))
        prefix = b"fLaC" + b"".join(
            bytes([kind | (128 if index == len(metadata) - 1 else 0)]) +
            len(payload).to_bytes(3, "big") + payload
            for index, (kind, payload) in enumerate(metadata))
        self.track.write_bytes(prefix + source[offset:])
        self.original_hash = hashlib.sha256(self.track.read_bytes()).digest()
        self.convert()
        self.assertEqual(Path(str(self.mp3()) + ".flac-metadata").read_bytes(), prefix)
        self.assertEqual(sum(name == b"APIC" for name, _ in id3_frames(self.mp3().read_bytes())), 2)
        self.convert(target="flac")
        self.assertEqual(Path(str(self.destination("flac") / self.name) + ".flac-metadata").read_bytes(), prefix)
        self.assertEqual(len([s for s in self.probe(self.destination("flac") / self.name)["streams"]
                             if s.get("disposition", {}).get("attached_pic")]), 2)

    def test_truncated_audio_never_installed(self):
        source = self.fixture.read_bytes()
        self.track.write_bytes(source[:len(self.prefix) + (len(source) - len(self.prefix)) // 2])
        self.original_hash = hashlib.sha256(self.track.read_bytes()).digest()
        self.convert(success=False)
        self.assertFalse(self.mp3().exists())
        self.assertFalse(list(self.output.glob(".afc-convert-*")))
        self.convert(success=False, target="flac")
        self.assertFalse((self.output / self.name).exists())
        self.assertFalse(Path(str(self.output / self.name) + ".flac-metadata").exists())

    @unittest.skipUnless(os.name == "nt", "Windows deny-delete replacement failure")
    def test_failed_replacement_restores_sidecar(self):
        self.destination().mkdir(parents=True)
        self.mp3().write_bytes(b"existing MP3")
        sidecar = Path(str(self.mp3()) + ".flac-metadata")
        sidecar.write_bytes(b"existing sidecar")
        with deny_delete(self.mp3()):
            self.convert("--overwrite", success=False)
            self.assertEqual(self.mp3().read_bytes(), b"existing MP3")
            self.assertEqual(sidecar.read_bytes(), b"existing sidecar")
            self.assertEqual(self.audit(self.destination())["errorType"], "IO")
            self.assertFalse(list((self.output / "converted-mp3").glob("ERROR_*")))

    @unittest.skipUnless(os.name == "nt", "Windows deny-delete replacement failure")
    def test_failed_flac_replacement_restores_sidecar(self):
        self.destination("flac").mkdir(parents=True)
        target = self.destination("flac") / self.name
        target.write_bytes(b"existing FLAC")
        sidecar = Path(str(target) + ".flac-metadata")
        sidecar.write_bytes(b"existing sidecar")
        with deny_delete(target):
            self.convert("--overwrite", success=False, target="flac")
            self.assertEqual(target.read_bytes(), b"existing FLAC")
            self.assertEqual(sidecar.read_bytes(), b"existing sidecar")

    def test_flac_rates_channels_silence_and_short_audio(self):
        for rate, channels, duration in ((44100, 1, "0.02"), (96000, 2, "0.1"), (48000, 6, "0.4")):
            self.track.unlink()
            checked(ARGS.ffmpeg, "-v", "error", "-f", "lavfi", "-i",
                    f"anullsrc=r={rate}:cl={channels}c", "-t", duration, "-c:a", "flac", self.track)
            self.original_hash = hashlib.sha256(self.track.read_bytes()).digest()
            self.convert("--overwrite", target="flac")
            audio = self.probe(self.destination("flac") / self.name)["streams"][0]
            self.assertEqual((audio["sample_rate"], audio["channels"]), ("44100", channels))

    def test_configured_format_profiles_and_encoder_tuning(self):
        config = self.work / "profiles.json"
        settings = {
            "Library": {"OutDirectory": str(self.output)},
            "Conversion": {"MetadataSidecars": {"ConvertToFlac": "required", "ConvertToMp3": "required"}},
            "Tools": {"FFmpeg": {
                "Executable": str(ARGS.ffmpeg),
                "Flac": {"SampleRateHz": 48000, "BitsPerSample": 24, "CompressionLevel": 8,
                         "Resampler": {"DitherMethod": "none"},
                         "ExtraEncoderOptions": {"lpc_type": 2, "max_partition_order": 6}},
                "Mp3": {"SampleRateHz": 32000, "VbrQuality": 8,
                        "ExtraEncoderOptions": {"reservoir": 0, "joint_stereo": 0}},
            }},
        }
        config.write_text(json.dumps(settings), encoding="utf-8")
        self.convert(target="flac", config=config)
        target = self.destination("flac") / self.name
        audio = self.probe(target)["streams"][0]
        self.assertEqual((audio["sample_rate"], audio["bits_per_raw_sample"], audio["channels"]),
                         ("48000", "24", 2))
        def pcm(path):
            result = subprocess.run([str(ARGS.ffmpeg), "-v", "error", "-i", str(path),
                                     "-map", "0:a:0", "-f", "s24le", "-"], capture_output=True, check=True)
            return result.stdout
        self.assertEqual(pcm(target), pcm(self.track), "Compression-only tuning changed decoded audio")
        settings["Tools"]["FFmpeg"]["Flac"]["SampleRateHz"] = 96000
        settings["Tools"]["FFmpeg"]["Flac"]["Resampler"].update({"Engine": "soxr", "Precision": 28})
        config.write_text(json.dumps(settings), encoding="utf-8")
        self.convert("--overwrite", target="flac", config=config)
        audio = self.probe(target)["streams"][0]
        self.assertEqual((audio["sample_rate"], audio["bits_per_raw_sample"]), ("96000", "24"))
        self.convert(config=config)
        audio = self.probe(self.mp3())["streams"][0]
        self.assertEqual((audio["codec_name"], audio["sample_rate"], audio["channels"]), ("mp3", "32000", 2))
        self.assertLess(abs(float(self.probe(self.mp3())["format"]["duration"]) - 1.3), 0.15)
        low_quality_bytes = self.mp3().stat().st_size
        self.convert("--overwrite", "--mp3-quality", "0", config=config)
        self.assertGreater(self.mp3().stat().st_size, low_quality_bytes)

    def test_unsafe_encoder_options_fail_before_output_creation(self):
        for target, option in (("Flac", "i"), ("Mp3", "filter_complex"), ("Flac", "progress")):
            config = self.work / "unsafe-options.json"
            config.write_text(json.dumps({"Tools": {"FFmpeg": {
                target: {"ExtraEncoderOptions": {option: 1}}
            }}}), encoding="utf-8")
            self.convert(success=False, target=target.lower(), config=config)
            self.assertFalse(self.output.exists())


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--converter", type=lambda value: Path(value).resolve(), required=True)
    parser.add_argument("--ffmpeg", type=lambda value: Path(value).resolve(), required=True)
    parser.add_argument("--ffprobe", type=lambda value: Path(value).resolve(), required=True)
    parser.add_argument("--audit-checker", type=lambda value: Path(value).resolve())
    parser.add_argument("--schema-checker", type=lambda value: Path(value).resolve())
    parser.add_argument("--taglib-debug", type=int, choices=(0, 1), default=0)
    ARGS, remaining = parser.parse_known_args()
    unittest.main(argv=[__file__, *remaining])
