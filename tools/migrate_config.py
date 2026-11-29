"""Merge the installed toolkit's versioned defaults into the current user's config."""

import argparse
import json
import os
from pathlib import Path
import subprocess
import sys


def migrate(executable, config, check_only):
    with subprocess.Popen([executable, "--worker"], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          text=True, encoding="utf-8") as worker:
        def event():
            line = worker.stdout.readline()
            if not line:
                raise ValueError("Worker closed before completing the upgrade request.")
            value = json.loads(line)
            if value.get("protocolVersion") != 1:
                raise ValueError("Incompatible toolkit worker protocol.")
            return value

        def run(operation, **params):
            if operation not in ready["capabilities"]:
                raise ValueError(f"Installed toolkit does not support {operation}. Upgrade the toolkit first.")
            if config:
                params["configPath"] = str(config)
            request = dict(protocolVersion=1, requestId=operation, type="run",
                           operation=operation, parameters=params)
            worker.stdin.write(json.dumps(request) + "\n")
            worker.stdin.flush()
            output = []
            while True:
                reply = event()
                if reply.get("requestId") != operation:
                    raise ValueError("Unexpected worker response.")
                if reply["type"] == "error":
                    raise ValueError(reply["message"])
                if reply["type"] == "output":
                    output.append(reply["text"])
                if reply["type"] == "completed":
                    if reply["status"] != "succeeded" or reply["exitCode"] != 0:
                        raise ValueError(f"{operation} failed; see toolkit diagnostics above.")
                    return json.loads("".join(output))

        try:
            ready = event()
            if ready.get("type") != "ready" or not isinstance(ready.get("capabilities"), list):
                raise ValueError("Missing toolkit worker handshake.")
            status = run("checkConfigurationUpgrade")
            if not status["needsMigration"]:
                print(f"{status['path']}: already at config version {status['targetVersion']}.")
            elif check_only:
                print(f"{status['path']}: migration available ({status['installedVersion']} -> "
                      f"{status['targetVersion']}). No changes made.")
            else:
                snapshot = run("migrateConfiguration", configRevision=status["revision"])
                print(f"{snapshot['path']}: migrated to {snapshot['configuration']['Version']}. "
                      f"Backup: {snapshot['path']}.bak")
            worker.stdin.close()
            if worker.wait() != 0:
                raise ValueError("Toolkit worker exited unsuccessfully.")
        finally:
            if worker.poll() is None:
                worker.kill()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    name = "AudioLibraryToolkit.exe" if os.name == "nt" else "AudioLibraryToolkit"
    parser.add_argument("--backend", type=Path, default=Path(__file__).resolve().with_name(name),
                        help="Toolkit executable (default: beside this installed script)")
    parser.add_argument("--config", type=Path, help="Existing config (default: toolkit per-user path)")
    parser.add_argument("--check", action="store_true", help="Report upgrade availability without writing")
    args = parser.parse_args()
    try:
        migrate(args.backend.resolve(), args.config, args.check)
    except (OSError, ValueError, KeyError) as error:
        sys.exit(f"Config migration: {error}")


if __name__ == "__main__":
    main()
