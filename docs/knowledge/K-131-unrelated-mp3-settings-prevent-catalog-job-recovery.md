---
id: K-131
kind: defect
title: "Unrelated MP3 settings prevent catalog job recovery"
area: [AudioLibraryToolkit]
status: fixed
created: 2026-12-09
reviewed: 2026-12-09
cites:
  - path: AudioLibraryToolkit/src/app/JobInvocation.cpp
    symbol: JobInvocation.Fingerprint
  - path: AudioLibraryToolkit/src/app/ApplicationServices.cpp
    symbol: bindJob
---

**Fact:** `JobInvocation::Fingerprint` includes the whole configured `FFmpeg` object for catalog jobs.
An isolated generated-file reproduction paused a Standard catalog, changed only `Tools.FFmpeg.Mp3.VbrQuality`,
and found that `bindJob` refused resume with "different settings". Catalog resume does not allow accepting this
change. Its suggested new catalog run is also refused because the paused job still reserves the source.

**Why it matters:** Adjusting conversion quality can strand unrelated saved extraction work. Recovery requires
restoring the old configuration or dismissing the catalog job and losing its reusable checkpoint. A repair should
compare settings that can actually alter the catalog result while retaining extraction compatibility, saved
generation checks and source reservations.
