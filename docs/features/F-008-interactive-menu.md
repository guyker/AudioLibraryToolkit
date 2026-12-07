# F-008: Interactive menu, preview and confirmation

Status: active

## Behaviour
Running with no arguments uses the first-run setup and required configuration described in F-007, then shows the
numbered menu: **Convert library**, **Catalog library**, **Find duplicate albums**, **Inspect & repair files**, and
**More tools**. More tools contains **Unfinished work** and **Manage catalogs**. Operations use configured active
libraries. Every mutating option prints
an operation preview (inputs, outputs, counts, overwrite effects) and runs only after the user types exactly `RUN`;
`BACK` returns to the menu; `EXIT`, Enter, any other text or EOF cancels without executing the operation.
The Convert library flow contains the target selection for FLAC, MP3, Opus or AAC. `PRESET` uses an existing configured
preset; the preview shows the effective profile fingerprint. The menu lists unfinished jobs at
start (F-014).
Conflicts block the run before installing output. For option 1, when only existing destinations
block (no duplicate paths or overwrite), the preview offers `UPDATE` to keep current outputs and convert new or
changed sources for that run; Enter still cancels. After a started or failed operation a summary reports Completed, Partially
completed or Failed with confirmed counts, and the program exits. Duplicate review also reports `Stopped by user`
when ended early. `0` or EOF at the menu exits; `?` shows help.
Option 4 defaults to all active libraries. `LIBRARIES` changes the selection; `SUBTREE` selects a contained relative
folder when one library is selected. The subtree path is preserved under the library's repair output.
Enter `CATEGORIES` to change categories or answer the existing
overwrite prompt directly. Metadata repair is the default; optional stream repairs change file bytes but never
decoded PCM. Option 4 writes into `OutDirectory/repaired-metadata/<mediaName>` without
modifying sources; it copies only folders with safe repairs and requires `RUN` after preview. A repair output that
overlaps another active library's source or another library's repair output (for example, duplicate `mediaName`
values) blocks the run before any repair is installed. Redundant MP3 ID3v1
removal is offered per run and defaults to NO. See F-011 for the
supported repair and manual-review cases.
After the initial `RUN`, option 3 pauses per duplicate group, with a numbered evidence/metadata recap beside the
choice prompt; an optional whole-folder copy to `quarantine` requires
its own path preview and exact `COPY` confirmation (F-005); sources are never changed. Enter continues the review rather than canceling it.
Before the Catalog library preview, a per-run YES/NO prompt selects byte-exact FLAC metadata archives; Enter keeps the
configured default (normally NO), and BACK/EXIT/EOF cancels before the scan. `JSON` toggles the separate JSON export;
it defaults to off. The preview shows the selected outputs. Native FLAC archives are per-run; disabling them does
not remove earlier archives. The operation writes to shared SQLite, which duplicate matching reads directly.
`GROUPS` configures optional raw-tag, findings, integrity and signal extraction for the current run. Identity,
technical properties, normalized tags and structure remain mandatory; signal requires integrity. The profile supplies
defaults, and group choices do not change saved configuration.
The preview also counts folders that
will be skipped beyond `RecursionDirectorySearchDepth`; a source symlink or reparse point instead fails preflight
with its path before a scan starts. The completion summary counts committed libraries, even if an optional export fails.
An exception is a scan preview preflight or discovery failure: it attempts to write a diagnostic report to a safe
system temporary directory and logs its location; it does not install a catalog.
The menu uses the same [operation-based output layout](../../AudioLibraryToolkit/README.md#output-layout) as CLI commands.
After a successful catalog scan and the `RUN` confirmation, the menu previews how many currently present catalog files
would be removed. More than 20% or more than 500 removals requires typing exact `REMOVE` before SQLite publication;
any other response cancels publication for that library. Previously committed libraries are not rolled back.
Menu option 3 and Desktop duplicate matching use committed records from the shared SQLite catalog.

## Entry points
- `app/AudioLibraryToolkitMain.cpp#RunLegacyMenu`, `app/AudioLibraryToolkitMain.cpp#GetUserAction`, `app/AudioLibraryToolkitMain.cpp#ConfirmPreview`,
  `app/AudioLibraryToolkitMain.cpp#ManualOperationSummary`

## Design and knowledge
- DESIGN: `AudioLibraryToolkit/DESIGN.md` → Entry points; Key flows
- K-024 confirmed progress and partial completion, K-120 operation-specific output and shared catalog storage,
  K-121 mass-removal authorization, K-123 mandatory catalog evidence and optional group coverage

## Acceptance checks
- [ ] Canceling at the confirmation writes no operation output. Inspect & repair files retains its temporary HTML preview;
      a scan preview failure may write a temporary diagnostic report.
- [ ] The menu cannot start without an output root and at least one active configured library.
- [ ] `BACK` returns to the menu; EOF on stdin exits cleanly.
- [ ] Option 5 opens the More tools submenu; it offers Unfinished work and Manage catalogs, and 0 returns to the main menu.
- [ ] Manage catalogs displays committed SQLite library status, profile and counts; `FORGET` deactivates the
  selected catalog without deleting records, exports or source files.
- [ ] Manage catalogs validates SQLite integrity and foreign keys and can re-export committed JSON without reopening
  source audio or replacing scan-time exports.
- [ ] Manage catalogs also verifies existing JSON export manifests, hashes, records and album fragments, plus the
  latest FLAC archive manifest and hashes, without opening source audio; absent optional exports are not errors.
- [ ] A valid older JSON export is identified by its producing run and labelled older, not corrupt.
- [ ] `BACKUP` requires `RUN` and produces a standalone SQLite snapshot and matching SHA-256 manifest outside sources.
- [ ] Validate rejects missing schema/enum documentation or inconsistent run references without repairing the database.
- [ ] Catalog library can enable or disable FLAC archives before the preview without changing saved configuration.
- [ ] `GROUPS` toggles optional groups for the current run, preserves mandatory duplicate-matching evidence, and
      does not alter saved configuration.
- [ ] Catalog library defaults to active libraries; `LIBRARIES` selects one or more configured libraries without
  changing saved configuration.
- [ ] Catalog library requires `REMOVE` for mass reconciliation after `RUN`; cancellation leaves shared catalog rows unchanged.
- [ ] Inspect & repair files defaults to **Inspect only**, with findings and a temporary HTML report but no audio
  output. **Create repaired copies** previews proposed fixes and requires `RUN` before writing audio.
- [ ] Inspect & repair files rejects two active libraries whose repair outputs collide without creating output.
- [ ] A conflict in one library blocks all libraries.
- [ ] Summary counts match files actually installed.
- [ ] Catalog library publishes SQLite by default; Find duplicate albums does not require a JSON export.

## Known limitations
- Catalog and duplicate menu operations use configured library identities; the menu does not accept ad-hoc source roots.
