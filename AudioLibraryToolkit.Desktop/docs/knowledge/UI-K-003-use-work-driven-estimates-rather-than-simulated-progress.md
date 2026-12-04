---
id: UI-K-003
kind: decision
title: "Use work-driven estimates rather than simulated progress"
area: [Desktop]
status: active
created: 2026-11-30
reviewed: 2026-12-04
cites:
  - path: apps/desktop/renderer/src/progressPresentation.mjs
    symbol: progressPresentation
  - path: apps/desktop/renderer/src/RunProgress.tsx
    symbol: RunProgress
---

**Fact:** The Desktop deliberately presents one labeled overall stage-weighted estimate rather than only a
per-stage percentage. `progressPresentation` consumes worker estimates while elapsed time remains independent;
`RunProgress` makes that uncertainty visible instead of suggesting measured whole-run completion.

**Why it matters:** Users need a consistent sense of overall progress across operations, including long single-file
work where installed counts legitimately pause. Hiding the estimation label or animating percentages by time would
misrepresent that work and make stalled operations appear healthy.

**Rejected:** Phase-only percentages do not answer the requested overall-progress question. Artificial timed
advancement invents work. Historical-duration estimation would add persistent profiling and hardware-dependent
predictions beyond this workflow; it is not required to deliver a clearly labeled work-driven estimate.
