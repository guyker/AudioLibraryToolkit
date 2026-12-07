---
id: K-124
kind: decision
title: "A per-run metadata sidecar choice overrides disabled/optional policies but cannot turn off a required sidecar and is never persisted"
area: [AudioLibraryToolkit]
status: active
created: 2026-12-07
reviewed: 2026-12-07
cites:
  - path: AudioLibraryToolkit/include/app/AppSettings.h
    symbol: MetadataSidecarSettings.Resolve
---

**Fact:** `MetadataSidecarSettings::Resolve(target, optional<MetadataSidecarFormat>, err)` honours a requested `binary` or `json` sidecar even when the configured policy is `disabled`, returns none for a requested `none` under `disabled`/`optional`, and reports a configuration error for `none` under `required`. The choice arrives as CLI `convert --metadata-sidecar` or worker `metadataSidecar`, is recorded in the job invocation for Resume, and is never written to `config.json`. The Desktop Convert form shows it as one None/Binary/JSON select defaulting to the effective Settings value (user request, 2026-12-07: changes outside Settings must be session-only).

**Why it matters:** The previous "Disable optional metadata sidecars" checkbox did nothing under the default `disabled` policy, so leaving it unchecked still produced no sidecars and confused users. `required` remains the only lock because it is an archive guarantee configured deliberately in Settings.

**Rejected:** Copying the whole `MetadataSidecars` block (all four target policies plus Format) into the Convert form: only the selected target matters for a run and policies are configuration semantics, not run choices. Keeping a disable-only checkbox: it cannot enable sidecars and is meaningless under `disabled`.
