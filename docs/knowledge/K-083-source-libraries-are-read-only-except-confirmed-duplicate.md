---
id: K-083
kind: decision
title: "Source libraries are read-only except confirmed duplicate moves"
area: [AudioLibraryToolkit]
status: active
supersedes: [K-076, K-077]
created: 2026-11-30
reviewed: 2026-12-03
cites:
  - path: AudioLibraryToolkit/src/duplicates/DuplicateReview.cpp
    symbol: removeVerifiedSource
  - path: AudioLibraryToolkit/src/duplicates/DuplicateReview.cpp
    symbol: "DuplicateReview::ReviewGroup"
  - path: AudioLibraryToolkit/src/app/AudioLibraryToolkitMain.cpp
    symbol: ScanFolderProcessJSONAndFindDuplicates
  - path: AudioLibraryToolkit/src/app/WorkerProtocol.cpp
    symbol: makeOptions
---

**Fact:** The user requires source libraries to stay read-only in every option, command, worker request and failure
path, with one sanctioned exception: removing duplicate albums the user explicitly selected in "Find duplicates". The
exception is reachable only through a worker `duplicates` request with `duplicateSelectionAction: "move"` and a
non-empty `duplicateQuarantinePaths` (`makeOptions`); there is no CLI flag, and the interactive menu stays copy-only.
`ScanFolderProcessJSONAndFindDuplicates` recomputes current groups, refuses unknown, nested or duplicate selections,
and refuses the whole request before any filesystem action when a group would lose every album
(`duplicate-selection-invalid`); a selection that disconnects the survivors is refused per group. Each accepted album
goes through `DuplicateReview::ReviewGroup`: whole-folder copy to
`OutDirectory/removed-duplicates/album-<time>-<sequence>/`, byte-for-byte verification and a source recheck, then
`removeVerifiedSource` deletes only inventoried entries whose size and modification time are unchanged, directories
bottom-up and non-recursively, so new or changed content stops removal. The sibling `move.json` records `mode` and
`copying` -> `removing-source` -> `moved`. A failure keeps the verified copy and reports `duplicate-move-failed`.

**Why it matters:** Source libraries are the user's authoritative copies; any other write (temporary, marker,
receipt) still breaks the trust contract. Duplicate cleanup is the only place the user authorized removal, and only
for a confirmed, explicit album choice that leaves at least one connected edition per group.

**Rejected:** Copy-only quarantine with manual deletion (K-076) left the user to delete originals by hand. Deleting
without a verified output copy loses an edition irrecoverably. Recursive deletion of the album folder could remove
files added after inventory. Implicit whole-group selection or a CLI/menu move would bypass the explicit desktop
selection and confirmation.
