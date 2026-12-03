---
id: K-086
kind: trap
title: "Restrict inherited handles when launching FFmpeg children concurrently on Windows"
area: [AudioLibraryToolkit]
status: active
created: 2026-12-03
reviewed: 2026-12-03
cites:
  - path: AudioLibraryToolkit/src/conversion/MediaConversionTask.cpp
    symbol: runFFmpeg
---

**Fact:** On Windows, CRT/`std::ofstream` file handles are inheritable. With parallel conversion, `CreateProcessW(bInheritHandles=TRUE)` copied a sibling worker's open temporary sidecar handle into an FFmpeg child, so installing that sidecar failed with "being used by another process". `runFFmpeg` therefore uses `STARTUPINFOEXW` with `PROC_THREAD_ATTRIBUTE_HANDLE_LIST` limited to the null input and the pipe write end; POSIX pipes are `FD_CLOEXEC` and launches are serialized by a mutex.

**Why it matters:** Reverting to plain inheritance or adding concurrent process launches elsewhere reintroduces intermittent install failures that only appear under parallel jobs.
