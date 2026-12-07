"""Generate disposable FFmpeg fixtures and run a native regression executable."""

import hashlib
import subprocess
import sys
import tempfile
from pathlib import Path


def run(*arguments):
    subprocess.run([str(value) for value in arguments], check=True)


def main():
    if len(sys.argv) != 4 or sys.argv[1] not in {"preservation", "warnings", "taglib"}:
        raise SystemExit("usage: run_native_regression.py preservation|warnings|taglib TEST_EXECUTABLE FFMPEG")

    kind, executable, ffmpeg = sys.argv[1:]
    with tempfile.TemporaryDirectory(prefix="afc-native-test-") as temporary:
        root = Path(temporary)
        if kind == "preservation":
            fixture = root / "fixture.flac"
            cover = root / "cover.png"
            run(ffmpeg, "-v", "error", "-y", "-f", "lavfi", "-i",
                "color=c=red:s=16x16", "-frames:v", "1", cover)
            run(ffmpeg, "-v", "error", "-y", "-f", "lavfi", "-i",
                "sine=frequency=997:sample_rate=48000:duration=1", "-i", cover,
                "-map", "0:a", "-map", "1:v", "-c:a", "flac", "-sample_fmt", "s32",
                "-bits_per_raw_sample", "24", "-c:v", "copy", "-disposition:v", "attached_pic",
                "-metadata", "title=Native regression", fixture)
            progress_fixture = root / "progress-with-cover.flac"
            run(ffmpeg, "-v", "error", "-y", "-f", "lavfi", "-i",
                "sine=frequency=997:sample_rate=48000:duration=900", "-i", cover,
                "-map", "0:a", "-map", "1:v", "-c:a", "flac", "-sample_fmt", "s32",
                "-bits_per_raw_sample", "24", "-c:v", "copy", "-disposition:v", "attached_pic",
                progress_fixture)
            for name, color, size in (("large", "red", 128), ("resized", "red", 64), ("substitute", "blue", 64)):
                image = root / f"{name}.png"
                run(ffmpeg, "-v", "error", "-f", "lavfi", "-i", f"color=c={color}:s={size}x{size}",
                    "-frames:v", "1", image)
                run(ffmpeg, "-v", "error", "-i", fixture, "-i", image, "-map", "0:a", "-map", "1:v",
                    "-c", "copy", "-disposition:v", "attached_pic", "-metadata:s:v", "comment=Cover (front)",
                    "-metadata:s:v", "title=Front", root / f"{name}.flac")
            (root / "resized.sha256").write_text(hashlib.sha256((root / "resized.png").read_bytes()).hexdigest(),
                                                  encoding="ascii")
            run(executable, fixture, root, ffmpeg, progress_fixture)
        elif kind == "warnings":
            sine = root / "sine.wav"
            silence = root / "silence.wav"
            run(ffmpeg, "-v", "error", "-y", "-f", "lavfi", "-i",
                "sine=frequency=997:sample_rate=48000:duration=1", "-ac", "2",
                "-c:a", "pcm_s16le", sine)
            run(ffmpeg, "-v", "error", "-y", "-f", "lavfi", "-i",
                "anullsrc=channel_layout=stereo:sample_rate=48000", "-t", "1",
                "-c:a", "pcm_s16le", silence)
            run(executable, sine, silence)
        else:
            flac = root / "fixture.flac"
            mp3 = root / "fixture.mp3"
            cover = root / "cover.png"
            run(ffmpeg, "-v", "error", "-y", "-f", "lavfi", "-i",
                "color=c=red:s=16x16", "-frames:v", "1", cover)
            run(ffmpeg, "-v", "error", "-y", "-f", "lavfi", "-i",
                "sine=frequency=997:sample_rate=48000:duration=1", "-i", cover,
                "-map", "0:a", "-map", "1:v", "-c:a", "flac", "-sample_fmt", "s32",
                "-c:v", "copy", "-disposition:v", "attached_pic",
                "-metadata", "title=TagLib smoke", flac)
            run(ffmpeg, "-v", "error", "-y", "-f", "lavfi", "-i",
                "sine=frequency=997:sample_rate=48000:duration=1", "-i", cover,
                "-map", "0:a", "-map", "1:v", "-metadata", "title=TagLib smoke",
                "-c:a", "libmp3lame", "-c:v", "copy", "-disposition:v", "attached_pic", mp3)
            run(executable, flac, mp3)


if __name__ == "__main__":
    main()
