---
id: K-117
kind: decision
title: "Keep conversion updates and continuation explicit with manifest trust"
area: [AudioLibraryToolkit]
status: active
supersedes: [K-085]
created: 2026-12-06
reviewed: 2026-12-10
cites:
  - path: AudioLibraryToolkit/src/conversion/FolderConvert.cpp
    symbol: "FolderConvert::PrepareConversion"
---

**Fact:** Conversion rejects existing destinations by default and stops on the first failed file. Update mode trusts only
a completed or completed-with-errors schema-v2 audit matching the source and output roots, target and profile
fingerprint; resume may also trust the paused audit belonging to its validated job marker. It compares per-file
source/output snapshots (and associated cue-sheet snapshots) to keep current outputs or rebuild stale ones. Missing,
invalid or profile-mismatched manifests require one run-wide `rebuild` or `keep` choice; kept-unverified outputs remain
untrusted. Source snapshots are checked again before installation, and destinations whose sources disappeared are
reported but never deleted. `ContinueOnError` is a separate opt-in that records failed files, processes the remaining
items and ends `completed-with-errors`; structural and I/O failures still abort.

**Why it matters:** Update must not silently adopt or overwrite outputs it cannot verify, nor turn conversion into a
destructive mirror. Stop-on-error keeps partial output visible by default; clients must treat `completed-with-errors`
as a failure even though verified files may already have been installed.

**Rejected:** Using only source/output modification-time ordering, which misses profile changes; silently rebuilding
unverified outputs, which removes the user's choice; deleting orphan destinations, which risks data loss; and making
continue-on-error the default, which obscures early failures.
