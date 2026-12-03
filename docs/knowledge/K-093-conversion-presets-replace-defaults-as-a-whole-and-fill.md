---
id: K-093
kind: decision
title: "Conversion presets replace defaults as a whole and fill only unset run options"
area: [AudioLibraryToolkit]
status: active
created: 2026-12-03
reviewed: 2026-12-03
cites:
  - path: AudioLibraryToolkit/src/app/AppSettings.cpp
    symbol: mergeMissingSettings
  - path: AudioLibraryToolkit/src/app/AppSettings.cpp
    symbol: patchObjectText
  - path: AudioLibraryToolkit/include/conversion/ConversionOptions.h
    symbol: ApplyConversionPreset
---

**Fact:** `Conversion.Presets` is the one grouped object that configuration migration (`mergeMissingSettings`) does not top up with default members and that a settings patch (`patchObjectText`) replaces instead of merging, just as `ExtraEncoderOptions`. At run time `ApplyConversionPreset` copies a preset value only into options the request left unset, and rejects an explicitly given target that differs from the preset's target (`test_conversion_presets_fill_unset_options_and_reject_conflicts`, `tests/worker_protocol.py` presets patch).

**Why it matters:** Member-wise merging would resurrect presets the user deleted on every upgrade or save, and a preset that overrode explicit options would silently change a run the user had specified. Silently switching a requested `--to` would write a different format into a different output folder.

**Rejected:** Merging default presets into user sets (deleted presets reappear); presets overriding explicit options (surprising, unlike every other config default); letting the preset win over a conflicting `--to` (wrong output format without an error). Turning `DownmixToStereo` off explicitly against a preset is not expressible and remains a known limitation.
