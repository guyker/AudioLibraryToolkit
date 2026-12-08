"""Verify catalog mass-removal guards across the menu, CLI, and worker."""

import hashlib
import json
import os
import shutil
import sqlite3
import subprocess
import sys
import tempfile
from contextlib import closing, ExitStack
from pathlib import Path


def run_checked(command, env):
    result = subprocess.run(command, env=env, capture_output=True, text=True,
                            encoding="utf-8", errors="replace", timeout=120)
    if result.returncode:
        raise AssertionError(f"Command failed: {command}\n{result.stdout}\n{result.stderr}")
    return result


def current_file_counts(database):
    with closing(sqlite3.connect(database)) as connection:
        current = connection.execute("SELECT COUNT(*) FROM current_files").fetchone()[0]
        removed = connection.execute(
            "SELECT COUNT(*) FROM files WHERE removed_run IS NOT NULL AND removed_reason='not_found'"
        ).fetchone()[0]
        return current, removed


def worker_request(executable, operation, parameters, env):
    request = {"protocolVersion": 1, "requestId": "catalog-test", "type": "run",
               "operation": operation, "parameters": parameters}
    result = subprocess.run([executable, "--worker"], input=json.dumps(request) + "\n",
                            env=env, capture_output=True, text=True, encoding="utf-8",
                            errors="replace", timeout=120)
    if result.returncode:
        raise AssertionError(f"Worker process failed: {result.stdout}\n{result.stderr}")
    return [json.loads(line) for line in result.stdout.splitlines() if line.strip()], result


def worker_catalog(executable, library_id, config, allow_mass_removal, env):
    parameters = {"inputPath": library_id, "configPath": str(config),
                  "archiveFlacMetadata": True}
    if allow_mass_removal is not None:
        parameters["allowMassRemoval"] = allow_mass_removal
    events, result = worker_request(executable, "catalog", parameters, env)
    completed = next(event for event in events if event.get("type") == "completed")
    return completed, result


def unfinished_catalog_jobs(executable, env):
    events, _ = worker_request(executable, "listUnfinishedWork", {}, env)
    text = "".join(event.get("text", "") for event in events if event.get("type") == "output")
    records = [json.loads(line) for line in text.splitlines() if line.startswith("{")]
    return [(record["jobId"], record["status"]) for record in records if record.get("operation") == "catalog"]


def main():
    if len(sys.argv) != 3:
        raise SystemExit("usage: catalog_mass_removal.py CONVERTER FFMPEG")
    executable, ffmpeg = sys.argv[1:]

    with tempfile.TemporaryDirectory(prefix="afc-catalog-removal-") as temporary, \
            tempfile.TemporaryDirectory(prefix="afc-") as output_temporary, ExitStack() as cleanup:
        root = Path(temporary)
        env = os.environ.copy()
        if os.name == "nt":
            env["LOCALAPPDATA"] = str(root / "local-app-data")
            default_config = Path(env["LOCALAPPDATA"]) / "AudioLibraryToolkit" / "v1" / "config.json"
        elif sys.platform == "darwin":
            env["HOME"] = str(root / "home")
            default_config = (Path(env["HOME"]) / "Library" / "Application Support" /
                              "AudioLibraryToolkit" / "v1" / "config.json")
        else:
            env["XDG_CONFIG_HOME"] = str(root / "xdg-config")
            default_config = Path(env["XDG_CONFIG_HOME"]) / "AudioLibraryToolkit" / "v1" / "config.json"
        default_config.parent.mkdir(parents=True)

        library = root / "mass-removal-library"
        library.mkdir()
        first_track = library / "first.flac"
        second_track = library / "second.flac"
        subprocess.run(
            [ffmpeg, "-v", "error", "-y", "-f", "lavfi", "-i",
             "sine=frequency=997:sample_rate=44100:duration=1", "-c:a", "flac",
             "-metadata", "title=Mass removal fixture", str(first_track)],
            check=True,
        )
        shutil.copyfile(first_track, second_track)
        output = Path(output_temporary) / "out"
        archive_root = output / "catalog-archives"
        if os.name == "nt":
            archive_root = Path("\\\\?\\" + str(archive_root))
            def clean_archives():
                if archive_root.exists():
                    shutil.rmtree(archive_root)
            cleanup.callback(clean_archives)
        library_id = "01234567-89ab-4cde-8123-456789abcdef"

        def write_config(path, database):
            value = {
                "OutDirectory": str(output),
                "Catalog": {"DatabasePath": str(database)},
                "MediaDirectoryList": [{
                    "LibraryId": library_id,
                    "mediaPath": str(library),
                    "mediaName": "Mass removal library",
                    "isActive": True,
                }],
            }
            path.write_text(json.dumps(value), encoding="utf-8")

        cli_database = Path(output_temporary) / "cli-catalog.sqlite"
        worker_database = Path(output_temporary) / "worker-catalog.sqlite"
        menu_database = Path(output_temporary) / "menu-catalog.sqlite"
        cli_config = root / "cli-config.json"
        worker_config = root / "worker-config.json"
        menu_config = root / "menu-config.json"
        for config, database in (
            (cli_config, cli_database),
            (worker_config, worker_database),
            (menu_config, menu_database),
        ):
            write_config(config, database)
        default_config.write_text(json.dumps({
            "OutDirectory": str(output),
            "Catalog": {"DatabasePath": str(menu_database)},
            "MediaDirectoryList": [{
                "LibraryId": library_id,
                "mediaPath": str(library),
                "mediaName": "Mass removal library",
                "isActive": True,
            }],
        }), encoding="utf-8")

        catalog_command = [
            executable, "catalog", library_id, "--full-rescan",
            "--config", str(cli_config), "--output-dir", str(output),
        ]
        original = first_track.read_bytes()
        run_checked(catalog_command, env)
        if (output / "catalog-json").exists() or (output / "catalog-archives").exists():
            raise AssertionError("The default SQLite catalog run created an optional export.")
        worker_initial, result = worker_catalog(executable, library_id, worker_config, None, env)
        if worker_initial["status"] != "succeeded":
            raise AssertionError(f"Archive-only catalog failed: {worker_initial}\n{result.stderr}")
        [archive_manifest] = archive_root.glob("*/*/scan-manifest.json")
        archived = json.loads(archive_manifest.read_text(encoding="utf-8"))
        if sorted(item["sourcePath"] for item in archived["archives"]) != ["first.flac", "second.flac"]:
            raise AssertionError("The archive manifest omitted an extracted FLAC track.")
        for item in archived["archives"]:
            data = (archive_manifest.parent / item["file"]).read_bytes()
            if hashlib.sha256(data).hexdigest() != item["sha256"]:
                raise AssertionError("The archive manifest did not describe the installed bytes.")
        if (output / "catalog-json").exists():
            raise AssertionError("Archive-only catalog exported JSON album records.")

        export_key = "library-" + hashlib.sha256(library_id.encode()).hexdigest()
        blocked_export = output / "catalog-json" / export_key
        blocked_export.parent.mkdir()
        blocked_export.write_text("not a generated folder", encoding="utf-8")
        failed_config = root / "failed-export-config.json"
        failed_db = Path(output_temporary) / "failed-export.sqlite"
        write_config(failed_config, failed_db)
        failed_export = subprocess.run([
            executable, "catalog", str(library), "--store", "json", "--config", str(failed_config),
        ], env=env, capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=120)
        if (failed_export.returncode == 0 or current_file_counts(failed_db) != (2, 0) or
                blocked_export.read_text(encoding="utf-8") != "not a generated folder"):
            raise AssertionError(f"JSON failure did not preserve the SQLite commit and unrelated file.\n"
                                 f"{failed_export.stdout}\n{failed_export.stderr}")
        reports = [json.loads(path.read_text(encoding="utf-8"))
                   for path in (output / "catalog-reports" / export_key).glob("*/scan-report.json")]
        if not any(report["status"] == "failed" and report.get("sqliteCommitted") is True
                   and report.get("catalogJsonOutcome") == "failed"
                   and report.get("catalogArchiveOutcome") == "not-requested"
                   for report in reports):
            raise AssertionError("The export failure report did not distinguish the SQLite commit.")
        blocked_export.unlink()
        run_checked([*catalog_command, "--store", "json"], env)
        if not (blocked_export / "scan-manifest.json").is_file():
            raise AssertionError("JSON catalog did not publish a manifest.")

        second_library = root / "second-library"
        multi_config = root / "multi-config.json"
        multi_db = Path(output_temporary) / "multi.sqlite"
        write_config(multi_config, multi_db)
        multi_command = [executable, "catalog", library_id, str(second_library), "--config", str(multi_config)]
        missing_source = subprocess.run(multi_command, env=env, capture_output=True, timeout=120)
        if missing_source.returncode == 0 or multi_db.exists():
            raise AssertionError("A missing second source did not stop publication of the first one.")
        second_library.mkdir()
        shutil.copyfile(first_track, second_library / "track.flac")
        run_checked(multi_command, env)
        with closing(sqlite3.connect(multi_db)) as connection:
            identities = dict(connection.execute(
                "SELECT library_uid, current_root FROM libraries"))
        if (current_file_counts(multi_db) != (3, 0) or
                Path(identities.get(library_id, ".")) != library or
                not any(uid.startswith("adhoc:") and Path(path) == second_library
                        for uid, path in identities.items())):
            raise AssertionError(f"Multi-library CLI did not commit both library identities: {identities}")
        events, result = worker_request(executable, "listCatalogs",
                                        {"configPath": str(multi_config)}, env)
        output_text = "".join(event.get("text", "") for event in events if event.get("type") == "output")
        records = [json.loads(line) for line in output_text.splitlines() if line.startswith('{"name":')]
        if {record["libraryId"] for record in records if record["status"] == "ready"} != set(identities):
            raise AssertionError(f"Inventory did not expose both library IDs: {events}\n{result.stderr}")
        inventory = run_checked([executable, "catalogs", "--config", str(multi_config)], env)
        cli_records = [json.loads(line) for line in inventory.stdout.splitlines() if line.startswith('{"name":')]
        if {record["libraryId"] for record in cli_records if record["status"] == "ready"} != set(identities):
            raise AssertionError(f"CLI inventory did not expose both library IDs: {inventory.stdout}")
        duplicate_report = Path(output_temporary) / "duplicates.json"
        command = [executable, "duplicates", "--config", str(multi_config), "--report", str(duplicate_report)]
        for uid in identities:
            command.extend(("--library-id", uid))
        run_checked(command, env)
        report = json.loads(duplicate_report.read_text(encoding="utf-8"))
        if set(identities) != {collection["libraryId"] for collection in report["context"]["collections"]}:
            raise AssertionError("A shared catalog duplicate report lost library provenance.")
        run_checked([
            executable, "catalog", library_id,
            "--config", str(menu_config), "--output-dir", str(output),
        ], env)
        if any(current_file_counts(database) != (2, 0)
               for database in (cli_database, worker_database, menu_database)):
            raise AssertionError("The initial complete scan did not populate all test catalogs.")

        second_track.unlink()
        denied_cli = subprocess.run(catalog_command, env=env, capture_output=True, text=True,
                                    encoding="utf-8", errors="replace", timeout=120)
        if denied_cli.returncode == 0:
            raise AssertionError("CLI import accepted a mass removal without explicit consent.")
        if current_file_counts(cli_database) != (2, 0):
            raise AssertionError("Refused CLI mass removal changed catalog rows.")

        jobs_before_worker = {job for job, _ in unfinished_catalog_jobs(executable, env)}
        denied_worker, worker_result = worker_catalog(
            executable, library_id, worker_config, None, env)
        if denied_worker.get("status") != "failed":
            raise AssertionError(
                f"Worker import accepted mass removal without allowMassRemoval: "
                f"{denied_worker}\n{worker_result.stderr}")
        if not any(diagnostic.get("code") == "catalog-mass-removal-required"
                   for diagnostic in denied_worker.get("diagnostics", [])):
            raise AssertionError(
                f"Worker mass-removal refusal lacked its structured diagnostic: {denied_worker}")
        if current_file_counts(worker_database) != (2, 0):
            raise AssertionError("Refused worker mass removal changed catalog rows.")
        refused_jobs = [job for job, status in unfinished_catalog_jobs(executable, env) if status == "failed"]
        if not refused_jobs:
            raise AssertionError("Refused catalog runs left no failed unfinished-work record to supersede.")

        cli_approved = subprocess.run(
            [*catalog_command, "--allow-mass-removal"], env=env, capture_output=True,
            text=True, encoding="utf-8", errors="replace", timeout=120)
        if cli_approved.returncode:
            raise AssertionError(f"Explicit CLI approval failed: {cli_approved.stdout}\n{cli_approved.stderr}")
        if current_file_counts(cli_database) != (1, 1):
            raise AssertionError("Explicit CLI approval did not publish the removal.")

        worker_jobs = [job for job in refused_jobs if job not in jobs_before_worker]
        if len(worker_jobs) != 1:
            raise AssertionError(f"Expected one refused worker catalog job, found {worker_jobs}.")
        resume_events, worker_result = worker_request(
            executable, "resume", {"jobId": worker_jobs[0]}, env)
        resumed_denied = next(event for event in resume_events if event.get("type") == "completed")
        if resumed_denied.get("status") != "failed" or not any(
                diagnostic.get("code") == "catalog-mass-removal-required"
                for diagnostic in resumed_denied.get("diagnostics", [])):
            raise AssertionError(f"Resume bypassed the mass-removal safeguard: {resumed_denied}")
        if current_file_counts(worker_database) != (2, 0):
            raise AssertionError("Refused resume changed catalog rows.")
        resume_events, worker_result = worker_request(
            executable, "resume", {"jobId": worker_jobs[0], "allowMassRemoval": True}, env)
        worker_approved = next(event for event in resume_events if event.get("type") == "completed")
        if worker_approved.get("status") != "succeeded":
            raise AssertionError(
                f"Explicit worker approval failed: {worker_approved}\n{worker_result.stderr}")
        if current_file_counts(worker_database) != (1, 1):
            raise AssertionError("Explicit worker approval did not publish the removal.")
        remaining = [job for job, _ in unfinished_catalog_jobs(executable, env) if job in refused_jobs]
        if remaining:
            raise AssertionError(f"Authorized catalog runs did not supersede refused jobs: {remaining}")
        if first_track.read_bytes() != original or sorted(path.name for path in library.iterdir()) != ["first.flac"]:
            raise AssertionError("Catalog publication or export modified the source library.")

        menu_input = "2\n\nRUN\n\n"
        menu_cancel = subprocess.run(
            [executable], input=menu_input, env=env, capture_output=True, text=True,
            encoding="utf-8", errors="replace", timeout=120)
        if menu_cancel.returncode or "Type REMOVE" not in menu_cancel.stdout:
            raise AssertionError(
                f"Menu did not request the second mass-removal confirmation: "
                f"{menu_cancel.stdout}\n{menu_cancel.stderr}")
        if current_file_counts(menu_database) != (2, 0):
            raise AssertionError("Canceling the menu REMOVE prompt changed the catalog.")

        menu_approved = subprocess.run(
            [executable], input="2\nJSON\n\nRUN\nREMOVE\n", env=env, capture_output=True,
            text=True, encoding="utf-8", errors="replace", timeout=120)
        if menu_approved.returncode:
            raise AssertionError(
                f"Menu REMOVE approval failed: {menu_approved.stdout}\n{menu_approved.stderr}")
        if current_file_counts(menu_database) != (1, 1):
            raise AssertionError("Typing REMOVE did not publish the menu reconciliation.")

        menu_export = output / "catalog-json" / export_key
        previous_export = (menu_export / "scan-manifest.json").read_bytes()
        menu_incremental = subprocess.run(
            [executable], input="2\n\nRUN\n", env=env, capture_output=True,
            text=True, encoding="utf-8", errors="replace", timeout=120)
        if (menu_incremental.returncode or
                "Incremental scan cache contains 1 catalog record(s)." not in menu_incremental.stdout or
                current_file_counts(menu_database) != (1, 1) or
                (menu_export / "scan-manifest.json").read_bytes() != previous_export):
            raise AssertionError(
                "The menu should load the SQLite cache without refreshing the optional JSON export.\n"
                f"{menu_incremental.stdout}\n{menu_incremental.stderr}")
        validated = subprocess.run(
            [executable], input="5\n2\n1\n1\n0\n", env=env, capture_output=True,
            text=True, encoding="utf-8", errors="replace", timeout=120)
        if validated.returncode or "older snapshot" not in validated.stdout:
            raise AssertionError(f"Valid older export was rejected.\n{validated.stdout}\n{validated.stderr}")
        unknown_manifest = json.loads(previous_export)
        unknown_manifest["scanId"] = "unknown-producing-run"
        (menu_export / "scan-manifest.json").write_text(json.dumps(unknown_manifest), encoding="utf-8")
        try:
            unverified = subprocess.run(
                [executable], input="5\n2\n1\n1\n0\n", env=env, capture_output=True,
                text=True, encoding="utf-8", errors="replace", timeout=120)
            if not unverified.returncode or "not a committed run of the selected library" not in unverified.stdout:
                raise AssertionError(f"Unknown producing run was accepted.\n{unverified.stdout}\n{unverified.stderr}")
        finally:
            (menu_export / "scan-manifest.json").write_bytes(previous_export)
        backup = subprocess.run(
            [executable], input="5\n2\nBACKUP\nRUN\n0\n", env=env, capture_output=True,
            text=True, encoding="utf-8", errors="replace", timeout=120)
        copies = list((output / "catalog-backups").glob("catalog-backup-*/catalog.sqlite"))
        if backup.returncode or len(copies) != 1:
            raise AssertionError(f"Backup failed.\n{backup.stdout}\n{backup.stderr}")
        copy = copies[0]
        backup_manifest = json.loads(copy.with_name("backup-manifest.json").read_text(encoding="utf-8"))
        if (current_file_counts(copy) != (1, 1) or
                hashlib.sha256(copy.read_bytes()).hexdigest() != backup_manifest["sha256"]):
            raise AssertionError("The standalone backup did not preserve records or match its manifest.")
        verified = subprocess.run(
            [executable], input="2\nVERIFY\nJSON\n\nRUN\n", env=env, capture_output=True,
            text=True, encoding="utf-8", errors="replace", timeout=120)
        with closing(sqlite3.connect(menu_database)) as connection:
            record = connection.execute(
                "SELECT scan_tier, pcm_hash FROM current_files").fetchone()
        if verified.returncode or not record or record[0] != "integrity" or not record[1]:
            raise AssertionError(
                "The Verify profile must decode the track and publish its PCM hash.\n"
                f"{verified.stdout}\n{verified.stderr}")
        original_manifest = (menu_export / "scan-manifest.json").read_bytes()
        parked_track = root / "parked.flac"
        first_track.rename(parked_track)
        try:
            exported = subprocess.run(
                [executable], input="5\n2\n1\n3\nRUN\n0\n", env=env, capture_output=True,
                text=True, encoding="utf-8", errors="replace", timeout=120)
            manifest_path = (output / "catalog-json-reexports" /
                             "library-01234567-89ab-4cde-8123-456789abcdef" / "scan-manifest.json")
            if exported.returncode or not manifest_path.is_file():
                raise AssertionError(f"SQLite-only re-export failed.\n{exported.stdout}\n{exported.stderr}")
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
            batch = json.loads((manifest_path.parent / manifest["batches"][0]["file"]).read_text(encoding="utf-8"))
            if len(batch) != 1 or len(batch[0]["Tracks"]) != 1 or manifest["archives"]:
                raise AssertionError("JSON re-export did not retain the album and track without native archives.")
            if (menu_export / "scan-manifest.json").read_bytes() != original_manifest or first_track.exists():
                raise AssertionError("JSON re-export modified the original scan output or source tree.")
            unowned = manifest_path.parent / "media_out_unowned.json"
            unowned.write_bytes(b"unowned")
            before = manifest_path.read_bytes()
            rejected = subprocess.run(
                [executable], input="5\n2\n1\n3\nRUN\n", env=env, capture_output=True,
                text=True, encoding="utf-8", errors="replace", timeout=120)
            if not rejected.returncode or unowned.read_bytes() != b"unowned" or manifest_path.read_bytes() != before:
                raise AssertionError(f"Re-export replaced an unowned batch.\n{rejected.stdout}\n{rejected.stderr}")
            unowned.unlink()
        finally:
            parked_track.rename(first_track)
        forgotten = subprocess.run(
            [executable], input="5\n2\n1\n1\n5\n2\n1\n2\nFORGET\n0\n", env=env, capture_output=True,
            text=True, encoding="utf-8", errors="replace", timeout=120)
        with closing(sqlite3.connect(menu_database)) as connection:
            state = connection.execute("SELECT lifecycle_state FROM libraries").fetchone()
            files = connection.execute("SELECT COUNT(*) FROM files").fetchone()[0]
        if (forgotten.returncode or state != ("forgotten",) or files != 2 or not first_track.is_file()
                or "Validated 1 committed albums and 1 track records" not in forgotten.stdout):
            raise AssertionError(
                "Forgetting must deactivate the catalog without deleting records or audio.\n"
                f"{forgotten.stdout}\n{forgotten.stderr}")
        run_checked([executable, "catalog", library_id,
                     "--config", str(menu_config)], env)

        incomplete_library = root / "incomplete-library"
        incomplete_library.mkdir()
        shutil.copyfile(first_track, incomplete_library / "valid.flac")
        (incomplete_library / "invalid.flac").write_bytes(b"")
        incomplete_library_id = "11234567-89ab-4cde-8123-456789abcdef"
        incomplete_config = root / "incomplete-config.json"
        incomplete_database = root / "incomplete-catalog.sqlite"
        incomplete_settings = json.loads(cli_config.read_text(encoding="utf-8"))
        incomplete_settings["Catalog"]["DatabasePath"] = str(incomplete_database)
        incomplete_settings["MediaDirectoryList"] = [{
            "LibraryId": incomplete_library_id,
            "mediaPath": str(incomplete_library),
            "mediaName": "Incomplete library",
            "isActive": True,
        }]
        incomplete_config.write_text(json.dumps(incomplete_settings), encoding="utf-8")
        incomplete_scan = subprocess.run(
            [executable, "catalog", incomplete_library_id, "--full-rescan",
             "--config", str(incomplete_config)],
            env=env, capture_output=True, text=True, encoding="utf-8",
            errors="replace", timeout=120)
        if (incomplete_scan.returncode == 0 or
                (incomplete_database.exists() and current_file_counts(incomplete_database) != (0, 0))):
            raise AssertionError("An incomplete catalog extraction published database changes.")

        moved_library = root / "mass-removal-library-moved"
        library.rename(moved_library)
        unreachable_import = subprocess.run(
            [*catalog_command, "--allow-mass-removal"], env=env, capture_output=True,
            text=True, encoding="utf-8", errors="replace", timeout=120)
        if unreachable_import.returncode == 0 or current_file_counts(cli_database) != (1, 1):
            raise AssertionError("An unreachable source root was reconciled.")
        config = json.loads(default_config.read_text(encoding="utf-8"))
        config["MediaDirectoryList"][0]["mediaPath"] = str(moved_library)
        default_config.write_text(json.dumps(config), encoding="utf-8")
        moved_track = moved_library / first_track.relative_to(library)
        before = (moved_track.read_bytes(), moved_track.stat().st_mtime_ns)
        for selection in ("2\n\nRUN\n", "5\n2\n1\n4\n\n0\n"):
            result = subprocess.run([executable], input=selection, env=env, capture_output=True,
                                    text=True, encoding="utf-8", errors="replace", timeout=120)
            message = "to relink it" if selection.startswith("2") else "Relink canceled"
            if message not in result.stdout + result.stderr:
                raise AssertionError(f"Missing relink guard.\n{result.stdout}\n{result.stderr}")
            with closing(sqlite3.connect(menu_database)) as connection:
                current = connection.execute("SELECT current_root FROM libraries").fetchone()[0]
            if Path(current) != library:
                raise AssertionError("Unconfirmed action changed the committed root.")
        relinked = subprocess.run(
            [executable], input="5\n2\n1\n4\nRELINK\n0\n", env=env, capture_output=True,
            text=True, encoding="utf-8", errors="replace", timeout=120)
        with closing(sqlite3.connect(menu_database)) as connection:
            current = connection.execute("SELECT library_uid,current_root FROM libraries").fetchone()
            roots = connection.execute("SELECT COUNT(*) FROM library_roots").fetchone()[0]
        if (relinked.returncode or current[0] != library_id or Path(current[1]) != moved_library or roots != 2
                or (moved_track.read_bytes(), moved_track.stat().st_mtime_ns) != before):
            raise AssertionError(f"Explicit relink did not preserve identity and audio.\n{relinked.stdout}\n{relinked.stderr}")


if __name__ == "__main__":
    main()
