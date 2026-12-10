---
id: K-134
kind: decision
title: "Resume error-policy overrides apply to one session and never rewrite the saved job request"
area: [AudioLibraryToolkit]
status: active
created: 2026-12-10
reviewed: 2026-12-10
cites:
  - path: AudioLibraryToolkit/src/app/ApplicationServices.cpp
    symbol: resumeJob
---

**Fact:** `resume` replays the job's saved invocation, so changing a page or configuration error policy does not by
itself affect a resumed job. Worker `resume` accepts `continueOnError`/`maxErrors` (feature
`jobs.resume-error-policy.v1`, parsed in `app/WorkerProtocol.cpp#makeOptions`); `resumeJob` applies them to the
replayed convert or catalog options for that session only, replacing the whole policy (no `maxErrors` = no limit), and
rejects them for repair. `binding.invocation` stays the registry's saved request, and
`JobInvocation.cpp#fingerprintJob` excludes `jobs`, `continueOnError` and `maxErrors`, so no `acceptChanges` is needed.
The desktop compares its page policy with the saved invocation and asks before sending an override.

**Why it matters:** The saved request remains the job's original policy, which clients show and offer to restore.
A later resume without an override returns to that policy, so a one-off "continue despite errors" decision never
silently becomes permanent for the job.

**Rejected:** Persisting the override into the saved invocation (the record would no longer show the original policy,
and a one-off choice would carry over to every later resume); treating the error policy as output-shaping and
requiring `acceptChanges` (it does not change outputs, only how failures are handled); applying page settings
automatically on resume (silent, and other page settings would mix outputs within one job).
