---
applyTo: "AudioLibraryToolkit/src/**,AudioLibraryToolkit/include/**"
---

# Audio / C++

- Keep core C++ sources portable across Windows, Linux and macOS. CMake is the only build definition;
  isolate OS-specific APIs in narrow platform adapters or conditional implementations.
- Follow existing naming and error-handling conventions; use RAII with matching FFmpeg deleters and explicit
  ownership. Do not edit vendored `AudioLibraryToolkit/include/rapidjson/` or `external/` code unless requested.
- Check FFmpeg return codes; distinguish `EAGAIN`, EOF and failure. For decode/encode/resample changes, drain buffered
  output and verify sample formats (planar/interleaved), channel layouts, time bases and sample counts.
- FFmpeg log callback context is opaque: do not assume `AVFormatContext`. Keep callbacks and shared log access
  thread-safe; ensure asynchronous tasks finish before their captured objects are destroyed.
- Preserve existing conversion settings unless a change is requested. Do not silently change sample rate, bit depth,
  channels, tags or artwork. Lossless encoding does not make resampling or bit-depth reduction lossless.
- **Source libraries are strictly read-only, in every option, command, worker request and failure path.** Never create,
  modify, rename, retag, touch or delete any file or folder inside a source library (including temporaries, markers,
  locks, sidecars, logs, reports, receipts or databases). Put temporary and generated files only in the output tree or
  the system temp directory, and validate before writing that the destination neither is nor overlaps a source root
  (`isSameOrChildPath` in both directions, `ScopedCurrentDirectory::EnterValidatedDirectory`). Open source files for
  reading only. Features that would remove or replace originals must copy instead and leave deletion to the user. The
  single exception is the worker duplicate move (`duplicateSelectionAction: "move"`, K-083): only explicitly selected
  albums, at least one album kept per group, verified output copy first, then removal of only the unchanged
  inventoried entries. Never extend it to other operations, the CLI or the menu. Tests for any writing path must
  assert the source tree is unchanged, or for that move, that only the selected albums were removed.
- Use collision-safe temporary paths in the output and verified, recoverable replacement for output files.
- For CLI paths, check process exit status and handle Windows Unicode paths and argument quoting without interpreting
  filenames as shell syntax. Report failures explicitly.
- Keep program-authored console and log text (progress bars, spinners, markers) 7-bit ASCII; user data such as paths
  and tags stays UTF-8. Emit VT/ANSI sequences only after `PlatformUtils::EnableVirtualTerminal`/`EnableConsoleColors`
  succeeds (else `PlatformUtils::ClearConsoleLine`), and never inside spdlog messages, which also reach log files.
- Validate only with generated fixtures or disposable copies, never the user's library. For lossless re-encoding
  without signal changes, compare decoded PCM/sample counts and required metadata, not compressed-file hashes.
  For intentional signal changes, check requested properties and defined tolerances.
- When changing conversion behaviour, cover short/silent audio, representative formats/channels, Unicode paths,
  corrupt input and destination collisions; verify failure leaves originals intact. Build/exit success alone is not
  evidence of correct audio.
- Before editing, read the relevant `AudioLibraryToolkit/DESIGN.md` sections and feature entries. After editing, assess whether
  important behaviour, design, contracts, schemas or risks changed and update those documents only when needed. Do not
  create a change log for formatting, renames or behaviour-preserving refactors; follow the knowledge protocol.
