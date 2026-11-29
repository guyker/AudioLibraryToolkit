---
id: K-082
kind: decision
title: "Advance config version only after merging the installed template"
area: [AudioLibraryToolkit]
status: active
created: 2026-11-29
reviewed: 2026-11-29
cites:
  - path: AudioLibraryToolkit/src/app/AppSettings.cpp
    symbol: "AppSettingsJson::UpgradeConfiguration"
---

**Fact:** `AppSettingsJson::UpgradeConfiguration` compares the raw installed JSONC to the shipped template.
It publishes the new `Version` only together with the validated missing keys, using the checked content revision.

**Why it matters:** A read snapshot includes in-memory defaults even for keys absent on disk. Diffing that
snapshot could mark an incomplete migration as successful, or erase an existing choice made through a legacy alias.

**Rejected:** Stamping the version at install/startup or replacing user settings with a fresh template.
Neither establishes that the saved file gained the new keys without losing local choices.
