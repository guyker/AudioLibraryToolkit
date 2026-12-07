---
id: K-119
kind: decision
title: "Prefer decoded PCM evidence and revalidate before duplicate copies"
area: [AudioLibraryToolkit]
status: active
supersedes: [K-054]
created: 2026-12-06
reviewed: 2026-12-06
cites:
  - path: AudioLibraryToolkit/src/duplicates/DuplicateMatcher.cpp
    symbol: "DuplicateMatcher::EvaluatePair"
  - path: AudioLibraryToolkit/src/duplicates/DuplicateReview.cpp
    symbol: "DuplicateReview::ReviewGroup"
---

**Fact:** `DuplicateMatcher::EvaluatePair` accepts normalized album names, MusicBrainz release IDs, or recorded
audio hashes as candidate evidence. Decoded PCM SHA-256 takes precedence over declared FLAC MD5 when both tracks
have PCM hashes. Otherwise pairing may use disc/track, title or duration within the larger of two seconds or one
percent by default. Fuzzy names and partial coverage are opt-in. Before a confirmed quarantine copy, the application
checks the group's files, rereads match metadata and recomputes recorded PCM hashes; changed evidence refuses the copy.

**Why it matters:** A declared checksum is not proof that the audio decodes to the claimed samples, and a catalog
snapshot is not evidence of current contents.

**Rejected:** Matching by compressed size misses re-encodes. Relying on size and mtime alone misses metadata changes
that preserve both; fresh reads check the actual evidence used to match.
