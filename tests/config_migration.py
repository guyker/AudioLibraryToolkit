"""Exercise the shipped post-install script, worker transaction, and actual template together."""

import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def main(executable):
    with tempfile.TemporaryDirectory(prefix="alt-migrate-") as directory:
        root = Path(directory)
        env = dict(os.environ, HOME=directory, LOCALAPPDATA=directory, XDG_CONFIG_HOME=directory,
                   XDG_STATE_HOME=directory, PYTHONIOENCODING="utf-8")
        config_root = root / "Library" / "Application Support" if sys.platform == "darwin" else root
        config = config_root / "AudioLibraryToolkit" / "v1" / "config.json"
        script = executable.with_name("migrate_config.py")
        library = root / "source"
        library.mkdir()
        original = ('''// Keep the file header.
{
  // Keep this comment, path and per-library metadata.
  "Version": "1.0.0",
  "MediaDirectoryList": [{"LibraryId": "c0a80123-4567-489a-bcde-123456789abc", "mediaPath": %s, "custom": 9}],
  "RepairCategories": {"integrity": "detect" /* user decision */},
  "UseAsyncFFmpegCalls": false,
  "Custom": [null, 8],
  "CatalogExtensions": [".mp3"]
  ,"ExtraAudioQualityMetrics": true
  ,"FLACSettings": {"ffmpeg_exe_name": "ffmpeg.exe", "customEncoderNote": 5}
}
// Keep the file footer.''' % json.dumps(str(library))).encode()
        backup = config.with_suffix(".json.bak")

        def run(*args, success=True):
            res = subprocess.run([sys.executable, script, *args], cwd=root, env=env, timeout=30,
                                 capture_output=True, text=True, encoding="utf-8")
            assert (res.returncode == 0) == success, (res.stdout, res.stderr)
            return res.stdout

        def request(operation, **parameters):
            line = dict(protocolVersion=1, requestId="test", type="run", operation=operation,
                        parameters=dict(configPath=str(config), **parameters))
            res = subprocess.run([executable, "--worker"], input=json.dumps(line) + "\n", env=env,
                                 capture_output=True, text=True, encoding="utf-8", timeout=30, check=True)
            events = list(map(json.loads, res.stdout.splitlines()))
            assert operation in events[0]["capabilities"]
            return events[-1]["status"], "".join(e["text"] for e in events if e["type"] == "output")

        run("--check", success=False)
        assert not config.exists() and not backup.exists()
        config.parent.mkdir(parents=True, exist_ok=True)
        config.write_bytes(original)
        assert "migration available" in run("--check")
        assert config.read_bytes() == original and not backup.exists()
        status, output = request("checkConfigurationUpgrade")
        assert status == "succeeded"
        revision = json.loads(output)["revision"]
        assert request("saveConfiguration", configRevision=revision,
                       configurationPatch='{"Version":"1.1.0"}')[0] == "failed"
        assert config.read_bytes() == original and not backup.exists()
        # A failed backup must not install even just the new Version.
        backup.mkdir()
        run(success=False)
        assert config.read_bytes() == original and not config.with_suffix(".json.lock").exists()
        backup.rmdir()
        config.write_bytes(original + b"\n")
        assert request("migrateConfiguration", configRevision=revision)[0] == "failed"
        assert config.read_bytes() == original + b"\n" and not backup.exists()
        assert "migrated to" in run()
        migrated = config.read_bytes()
        assert backup.read_bytes() == original + b"\n"
        assert b"// Keep this comment" in migrated and b"/* user decision */" in migrated
        assert migrated.startswith(b"// Keep the file header.") and b"// Keep the file footer." in migrated
        # Inspect the on-disk keys, not a settings snapshot overlaid on built-in defaults.
        data = json.loads("\n".join(line for line in migrated.decode().splitlines()
                                    if not line.lstrip().startswith("//")).replace("/* user decision */", ""))
        shipped = executable.with_name("config.default.json")
        if not shipped.is_file():
            shipped = executable.parent.parent / "share" / "AudioLibraryToolkit" / shipped.name
        template = json.loads("\n".join(line for line in shipped
                                        .read_text(encoding="utf-8").splitlines() if not line.lstrip().startswith("//")))
        assert template.keys() <= data.keys() and data["Version"] == template["Version"]
        assert data["Repair"]["RepairCategories"] == {**template["Repair"]["RepairCategories"], "integrity": "detect"}
        assert data["Performance"]["UseAsyncMetadataReads"] is False and data["Custom"] == [None, 8]
        assert data["Library"]["MediaDirectoryList"] == [{
            "LibraryId": "c0a80123-4567-489a-bcde-123456789abc",
            "mediaPath": str(library), "custom": 9}]
        assert data["Scan"]["CatalogExtensions"] == [".mp3"]
        assert data["Tools"]["FFmpeg"]["Executable"] == "ffmpeg.exe"
        assert data["FLACSettings"]["customEncoderNote"] == 5
        assert "ExtraAudioQualityMetrics" not in data
        assert "MediaDirectoryList" not in data and "RepairCategories" not in data
        assert "already at" in run() and config.read_bytes() == migrated and backup.read_bytes() == original + b"\n"

        explicit = root / "custom settings.json"
        explicit.write_bytes(b'{"LogLevel":3}')
        assert "unversioned" in run("--config", explicit, "--check")
        run("--config", explicit)
        assert json.loads(explicit.read_bytes())["Logging"]["LogLevel"] == 3 and config.read_bytes() == migrated
        legacy_without_id = root / "legacy-without-library-id.json"
        legacy_without_id.write_text(
            '{\n  "MediaDirectoryList": [\n    { "mediaPath": ' + json.dumps(str(library)) +
            ', "isActive": true /* keep this comment */ }\n  ]\n}\n', encoding="utf-8")
        legacy_bytes = legacy_without_id.read_bytes()
        assert "migration available" in run("--config", legacy_without_id, "--check")
        run("--config", legacy_without_id)
        migrated_without_id_text = legacy_without_id.read_text(encoding="utf-8")
        migrated_without_id = json.loads(migrated_without_id_text.replace("/* keep this comment */", ""))
        library_id = migrated_without_id["Library"]["MediaDirectoryList"][0]["LibraryId"]
        assert len(library_id) == 36 and library_id.count("-") == 4
        assert str(library) == migrated_without_id["Library"]["MediaDirectoryList"][0]["mediaPath"]
        assert b"/* keep this comment */" in legacy_without_id.read_bytes()
        assert legacy_without_id.with_suffix(".json.bak").read_bytes() == legacy_bytes
        explicit = library / "config.json"
        explicit.write_bytes(original)
        run("--config", explicit, success=False)
        assert list(library.iterdir()) == [explicit] and explicit.read_bytes() == original

        for invalid in [b'{"Version":"10.0.0"}', b'{"Version":"1.99.0"}', b'{"Version":"invalid"}',
                        b'{"Version":3}', b'{"LogLevel":99}',
                        b'{"RepairCategories":{"container":"fix"}}', b'{"MetadataSidecars":[]}',
                        b'{"Custom":{"x":1,"x":2}}', b'{"Version":']:
            config.write_bytes(invalid)
            run(success=False)
            assert config.read_bytes() == invalid and backup.read_bytes() == original + b"\n"


if __name__ == "__main__":
    main(Path(sys.argv[1]).resolve())
