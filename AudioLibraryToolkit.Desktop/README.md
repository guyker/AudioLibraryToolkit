# AudioLibraryToolkit desktop client

This is a separate Electron project. It communicates with the C++ executable through
the toolkit's [public worker protocol v1](https://github.com/guyker/AudioLibraryToolkit/blob/main/docs/api/worker-protocol-v1.md); it does not link to backend code or share a
C++ ABI. Its build requires no backend checkout or C++ compiler.

Read the [design](DESIGN.md), [features](docs/features/index.md), [setup guide](docs/guides/setup.md),
[development/packaging guide](docs/guides/development.md) and [knowledge](docs/knowledge/index.md).

## Development

From this directory:

```text
npm ci
npm test
npm run build
npm run dev
```

`npm run package:win` creates a Windows NSIS installer; `npm run package:linux` creates a Linux AppImage. These package
the UI and TypeScript worker client, not the C++ backend or FFmpeg.

In the app's Settings, choose or discover a separately built `AudioLibraryToolkit` executable. Optionally select its
config file. Settings can load and edit an existing backend configuration or explicitly create an editable default
from the backend's shipped template, without overwriting an existing file. After a toolkit upgrade, open
**Settings > Backend connection**, load the existing configuration, and choose **Check for configuration update**.
The check shows whether an update is needed; confirm to migrate or cancel to leave the file alone. Every backend
setting is listed on a Settings tab; select or point at the "?" beside it for what it does and what changes when you
edit it. **Restore defaults** resets only the selected page after confirmation; review and Save to apply.
On Library & paths this clears the output root/source list, never the folders themselves.
Add and name source folders in **Settings > Library & paths**. Convert audio and Build a catalog use that configured
list rather than a second manual source field. Check one or more **Sources for this run**; initial checks follow
Settings, but changes (including temporarily checking a disabled source) stay private to this session.
Selected sources run sequentially, stopping on failure or cancellation. Conversion previews them all before confirmation.
Convert, repair and scan offer one **Pause** button. Choose **After the current album** (default) or
**After the current track** in **Settings > Library work > Pause policy**, then **Save library work settings**.
The saved policy also applies when resuming. Paused or interrupted (crashed or killed) runs
are listed under **Unfinished work**, where you can resume, retry failed items or dismiss them; the desktop and
toolkit must be updated together for this feature.
Same-path entries can be selected independently; selecting both warns about repeated work and processes both.
Each selected source shows an approximate album-folder count, calculated in the background without reading audio.
Conversion and repair show non-mutating
previews before execution; MP3 conversion has per-issue tag choices. Duplicate detection only writes a report; the report
lets you open each matching album's folder, select duplicate albums and confirm moving them out of the library to
`<output root>/removed-duplicates` (verified copy first; at least one album per group is always kept).
Find duplicates lists configured and discovered catalogs, showing incomplete or legacy catalogs as unavailable.
It immediately shows catalog-readiness checking, including current-stage counts when the backend provides them,
then saved-session lookup and report-loading feedback. **Skip automatic loading** opts out while checks are pending;
**Stop loading** cancels report preparation. Neither starts a fresh match automatically. Resume automatic loading,
reopen the session or start fresh when ready.
Catalog inputs and Find wait for those checks; inventory errors stay visible with a **Recheck catalog status** action.
The single-catalog form appears only after the backend reports that inventory is unsupported.
Select any ready set; Desktop updates matching after selection changes without rescanning audio, keeps the previous
report visible during replacement, and disables moves until results match the current selection. Completed reports
are reused only for the same selected catalogs and content. Find duplicates remembers the last completed report for
each selected catalog set/backend/configuration. Choose
**Open last completed session** to review it without searching again, or **Start a fresh session** for new results.
**Open existing report** also opens older JSON reports already on disk. Saved results are snapshots; review changed
albums before confirming a move. Results remain available when navigating between Library work pages.
After loading the report, Desktop can pre-check candidates using a configurable profile; each suggestion explains its
evidence, and you can change selections before separately confirming a move. Weak matches, edition differences,
incomplete evidence and unique companion files stay for review. The toolkit CLI/menu do not perform this automatic
selection.
The group list and individual groups collapse. **Match evidence & differences** separates matcher signals from
report-snapshot tag/audio differences, unpaired tracks, and differing or album-only companion files. Expand a group's
comparison to inspect aligned files, full tag differences, audio properties and scan-time artwork/integrity details
side by side before selecting an edition.
Recursive reports include nested CD/bonus tracks and SHA-256 differences for external artwork and companions.

The UI owns interaction, not media-processing policy. It uses only a compatible installed executable at runtime;
backend configuration, protocol validation, source protection and verified output installation remain authoritative.
The workspace's Node client is frontend-framework-independent and is not part of the toolkit installation.
