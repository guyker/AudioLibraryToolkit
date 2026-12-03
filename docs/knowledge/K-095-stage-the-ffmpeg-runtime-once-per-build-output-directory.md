---
id: K-095
kind: domain
title: "Stage the FFmpeg runtime once per build output directory"
area: ["External Dependencies"]
status: active
supersedes: [K-062]
created: 2026-12-03
reviewed: 2026-12-03
cites:
  - path: cmake/FFmpegSDK.cmake
    symbol: afc_stage_ffmpeg_runtime
---

**Fact:** `afc_stage_ffmpeg_runtime` gives each build output directory one shared staging target that copies the
locked `ffmpeg`/`ffprobe` tools and, on Windows, every SDK DLL beside the application and native test executables;
each executable depends on that target. Installation separately places the DLLs beside the installed application.
Previously each executable copied the same files with its own post-build command, and parallel Ninja builds failed
on Windows with `Error copying file (if different)` when several test executables in `tests/` copied at once.

**Why it matters:** Without the runtime files, the Windows loader cannot start the application or native tests.
Per-target copies into a shared directory reintroduce the intermittent parallel-build failure.
