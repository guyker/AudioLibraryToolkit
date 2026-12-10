import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


EXPECTED = {
    "faulty": {
        1: "flac.block-bounds", 2: "flac.frame-sizes", 3: "flac.recover-streaminfo-format",
        4: "flac.recover-streaminfo-format", 5: "flac.total-samples", 7: "flac.recover-streaminfo-order",
        10: "flac.recover-comment-count", 11: "flac.recover-comment-length",
    },
    "uncommon": {5: "flac.frame-sizes"},
    "subset": {
        **dict.fromkeys((24, 25, 26, 27), "flac.frame-sizes"),
        **dict.fromkeys((51, 54, 55), "flac.duplicate-comments"),
        58: "flac.picture-descriptor",
    },
}
REVIEW = {
    "faulty": {6: "flac.unsupported-stream", 8: "flac.unsupported-stream", 9: "flac.block-bounds"},
    "uncommon": {**dict.fromkeys(range(1, 5), "flac.stream-parameters"),
                 **dict.fromkeys((10, 11), "flac.unsupported-stream")},
    "subset": {},
}
SKIPPED = {"faulty": {6, 7, 11}, "uncommon": {10, 11}, "subset": set()}
FAILED = {"faulty": {1, 3, 8, 9}, "uncommon": set(range(1, 5)), "subset": set()}
FULL = ("--metadata-mode", "fix", "--integrity-mode", "fix", "--container-mode", "detect",
        "--decode-mode", "detect")


def number(name):
    return int(Path(name).name.split(" - ", 1)[0])


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def snapshot(folder):
    return {p.relative_to(folder): digest(p) if p.is_file() else None for p in folder.rglob("*")}


def metadata(path):
    with path.open("rb") as stream:
        assert stream.read(4) == b"fLaC", path
        blocks = []
        while True:
            header = stream.read(4)
            assert len(header) == 4, path
            length = int.from_bytes(header[1:], "big")
            data = stream.read(length)
            assert len(data) == length, path
            blocks.append((header[0] & 127, data))
            if header[0] & 128:
                return stream.tell(), blocks


def audio_digest(path, offset):
    with path.open("rb") as stream:
        stream.seek(offset)
        return hashlib.file_digest(stream, "sha256").hexdigest()


class Fixture:
    def __init__(self, tool, work):
        self.tool = tool
        self.work = work
        home = str(work / "home")
        self.env = dict(os.environ, HOME=home, LOCALAPPDATA=home, XDG_CONFIG_HOME=home)
        self.config = work / "config.json"
        self.config.write_text(json.dumps({"Catalog": {"DatabasePath": str(work / "catalog.sqlite")}}),
                               encoding="utf-8")

    def run(self, *args):
        return subprocess.run([self.tool, *args, "--config", self.config], env=self.env, cwd=self.work,
                              capture_output=True, timeout=150)

    def repair(self, folder, label, *options, preview=False, expected=0, status=None):
        output = self.work / label
        result = self.run("repair", folder, "--output-dir", output, "--jobs", "4", *options,
                          *(("--dry-run",) if preview else ()))
        assert result.returncode == expected, (label, result.stdout[-7000:], result.stderr[-7000:])
        target = output / "repaired-metadata" / folder.name
        if preview:
            assert not output.exists(), output
            report = json.loads(result.stdout)
        else:
            report = json.loads((target / "repair-report.json").read_bytes())
        assert report["status"] == (status or ("dry-run" if preview else
                                    "completed-with-findings" if expected else "completed")), report
        return report, target


def check_group(fixture, sources, group, size):
    folder = sources / group
    files = {number(p.name): p for p in folder.glob("*.flac")}
    assert set(files) == set(range(1, size + 1)), files

    baseline, _ = fixture.repair(folder, f"default-{group}", "--metadata-mode", "fix",
                                 preview=True, expected=1 if group != "subset" else 0)
    assert baseline["schemaVersion"] == 2 and "recoverFlac" not in baseline, baseline
    assert baseline["inspectedFiles"] == size
    assert {number(f["source"]) for f in baseline["findings"]} == {
        "faulty": {6, 7, 10, 11}, "uncommon": {1, 2, 3, 4, 10, 11}, "subset": {51, 54, 55, 58},
    }[group]

    if group == "faulty":
        ordinary, _ = fixture.repair(folder, "ordinary", *FULL, expected=1)
        assert ordinary["repairedFiles"] == 2 and "recoverFlac" not in ordinary
        assert {number(f["source"]) for f in ordinary["files"]
                if f["action"] == "repair" and f["status"] == "installed"} == {2, 5}
        detect, _ = fixture.repair(folder, "detect", "--metadata-mode", "detect",
                                   "--integrity-mode", "detect", "--recover-flac", preview=True, expected=1)
        assert not detect["files"] and any(f["rule"] == "flac.recover-streaminfo-order" for f in detect["findings"])

    report, target = fixture.repair(folder, f"recovered-{group}", *FULL, "--recover-flac",
                                    expected=1 if REVIEW[group] else 0)
    assert report["recoverFlac"] is True and report["inspectedFiles"] == size
    checks = {number(d["source"]): d["strictDecode"] for d in report["decodeChecks"]}
    assert checks == {i: ("failed" if i in FAILED[group] else "passed") for i in files if i not in SKIPPED[group]}
    repairs = {number(f["source"]): f for f in report["files"] if f["action"] == "repair"}
    assert report["repairedFiles"] == len(EXPECTED[group]) and repairs.keys() == EXPECTED[group].keys(), repairs
    findings = [(number(f["source"]), f["rule"]) for f in report["findings"]
                if f["status"] in ("manual-review", "unreadable")]
    assert {i for i, _ in findings} == REVIEW[group].keys(), findings
    assert all((i, rule) in findings for i, rule in REVIEW[group].items()), findings
    recheck = fixture.work / f"recheck-{group}"
    recheck.mkdir()
    for i, source in files.items():
        output = target / source.name
        if i not in repairs:
            assert digest(source) == digest(output), output
            continue
        receipt = repairs[i]
        assert receipt["status"] == "installed", receipt
        assert {r["rule"] for r in receipt["appliedRules"]} == {EXPECTED[group][i]}, receipt
        offset, blocks = metadata(output)
        if group != "faulty" or i != 11:
            assert offset == metadata(source)[0], output
        else:
            # The invalid declared length lands inside the audio; the recovered boundary is corroborated by the frame walk.
            assert offset == 98 and blocks[-1] == (1, bytes(8)), output
        assert audio_digest(source, offset) == audio_digest(output, offset), output
        if group == "faulty" or i == 5 or 24 <= i <= 27:
            proof = receipt["proof"]
            assert proof["status"] == "passed" and proof["unchangedBytes"] == "verified", proof
            assert proof["output"]["samplesPerChannel"] == proof["frameSamplesPerChannel"], proof
            assert proof["output"]["flacPcmMd5"] == blocks[0][1][18:34].hex(), proof
            if group == "faulty" and i != 5:
                # The original declaration must witness the repair, not a digest or count filled by it.
                original_info = (next(data for kind, data in metadata(source)[1] if kind == 0)
                                 if i != 11 else source.read_bytes()[8:42])
                assert blocks[0][1][18:34] == original_info[18:34]
                declared = int.from_bytes(original_info[10:18], "big") & ((1 << 36) - 1)
                assert declared == proof["output"]["samplesPerChannel"], proof
            if group == "faulty" and i in {1, 3, 7, 11}:
                assert proof["method"] == "original-streaminfo-md5-and-complete-unchanged-frames", proof
            else:
                assert proof["source"]["pcmSha256"] == proof["output"]["pcmSha256"], proof
        shutil.copyfile(output, recheck / output.name)

    clean, _ = fixture.repair(recheck, f"clean-{group}", *FULL, "--recover-flac", preview=True)
    assert not clean["findings"] and len(clean["decodeChecks"]) == len(repairs), clean
    assert all(d["strictDecode"] == "passed" for d in clean["decodeChecks"]), clean
    if group == "faulty":
        return files[1], files[10]


def negative_controls(fixture, header, comment):
    for label, status in (("absent-md5", "completed-with-findings"), ("wrong-md5", "failed"),
                          ("wrong-count", "completed-with-findings"), ("truncated", "completed-with-findings")):
        source = fixture.work / label
        source.mkdir()
        track = source / header.name
        data = bytearray(header.read_bytes())
        if label == "absent-md5":
            data[26:42] = bytes(16)
        elif label == "wrong-md5":
            data[26] ^= 1
        elif label == "wrong-count":
            data[25] ^= 1
        else:
            del data[-1:]
        track.write_bytes(data)
        before = snapshot(source)
        report, target = fixture.repair(source, f"refused-{label}", *FULL, "--recover-flac",
                                        expected=1, status=status)
        assert report["repairedFiles"] == 0 and not (target / track.name).exists(), report
        if label == "wrong-md5":
            assert report["files"][0]["proof"]["status"] == "refused", report
        assert snapshot(source) == before

    source = fixture.work / "ambiguous"
    source.mkdir()
    data = bytearray(comment.read_bytes())
    _, blocks = metadata(comment)
    end = 46 + len(blocks[1][1])
    data[end - 1] = 0xff  # The entry no longer contains valid UTF-8.
    (source / comment.name).write_bytes(data)
    before = snapshot(source)
    report, _ = fixture.repair(source, "ambiguous-preview", *FULL, "--recover-flac", preview=True, expected=1)
    assert {f["rule"] for f in report["findings"]} == {"flac.invalid-comments"}, report
    assert not report["files"] and snapshot(source) == before


def main():
    executable, corpus = (Path(arg).resolve() for arg in sys.argv[1:])
    groups = {"faulty": 11, "uncommon": 11, "subset": 64}
    if not (corpus / "README.txt").is_file():
        raise SystemExit("FLAC corpus missing: git submodule update --init -- external/test-data/flac-test-files")
    with tempfile.TemporaryDirectory(prefix="alt-flac-corpus-") as directory:
        work = Path(directory)
        fixture = Fixture(executable, work)
        sources = work / "fixtures"
        for group in groups:
            shutil.copytree(corpus / group, sources / group)
        before = snapshot(sources)
        for group, size in groups.items():
            controls = check_group(fixture, sources, group, size)
            if controls:
                negative_controls(fixture, *controls)
        assert snapshot(sources) == before, "Repair changed the disposable source tree"


if __name__ == "__main__":
    main()
