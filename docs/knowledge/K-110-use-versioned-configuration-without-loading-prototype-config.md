---
id: K-110
kind: decision
title: "Use versioned configuration without loading prototype config"
area: [AudioLibraryToolkit]
status: active
supersedes: [K-061]
created: 2026-12-06
reviewed: 2026-12-10
cites:
  - path: AudioLibraryToolkit/src/app/AppSettings.cpp
    symbol: "AppSettingsJson::LoadForCommandLine"
  - path: AudioLibraryToolkit/src/platform/PlatformUtils.cpp
    symbol: "PlatformUtils::UserConfigDirectory"
---

**Fact:** `PlatformUtils::UserConfigDirectory` places current settings under the per-user `AudioLibraryToolkit/v1`
directory. `AppSettingsJson::LoadForCommandLine` detects the former unversioned prototype `config.json` only to
print a notice; it never reads, changes or migrates that file. If the versioned config is missing, first-run setup
creates a fresh empty configuration and requires the user to provide library and output paths before operations run.

**Why it matters:** The application was not shipped, so prototype paths and settings are not trusted operational
configuration. Silently carrying them forward could direct work at unintended libraries or destinations.

**Rejected:** Reusing the unversioned file, copying its settings automatically, and inferring libraries or output
paths from the working directory are intentionally unsupported.
