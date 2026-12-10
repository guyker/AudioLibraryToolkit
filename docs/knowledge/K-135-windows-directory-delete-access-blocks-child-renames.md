---
id: K-135
kind: trap
title: "Windows directory DELETE access blocks child-file renames"
area: [AudioLibraryToolkit]
status: active
created: 2026-12-10
reviewed: 2026-12-10
cites:
  - path: AudioLibraryToolkit/src/repair/AudioRepair.cpp
    symbol: "SafeOutputTree"
  - path: AudioLibraryToolkit/src/platform/PlatformUtils.cpp
    symbol: "openLockedDirectory"
  - path: tests/repair_publication_windows.cpp
    symbol: "checkDirectoryHandles"
---

**Fact:** On Windows, holding an output directory open with `DELETE` access caused an atomic rename of a child
file to fail with `ERROR_SHARING_VIOLATION`, even when the directory handle allowed delete sharing.
`SafeOutputTree` and long-path output guards retain directory-listing handles without delete sharing; an
attributes-only handle does not stop directory renames.
Marker removal separately obtains delete access and verifies the directory identity before deleting it.

**Why it matters:** Job identity publication and repaired output installation both rename files inside guarded
directories. Giving guards delete access prevents repair from starting or completing even on a writable volume.
