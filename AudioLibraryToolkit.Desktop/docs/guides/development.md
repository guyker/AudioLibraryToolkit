# Development and packaging

From `AudioLibraryToolkit.Desktop`, using a supported Node.js/npm installation:

```text
npm ci
npm test
npm run build
npm run dev
```

Run `npm ci` again after moving this workspace so npm recreates its workspace links at the new location.
The root commands forward to module-local workspaces. Vite listens on `127.0.0.1:5173`; build before launching Electron.
To explicitly load that development URL in Electron, set `VITE_DEV_SERVER_URL` to `http://127.0.0.1:5173`.
The toolkit is not built by these commands. Select a separately installed executable in Settings for runtime checks.

```text
npm run package:win
npm run package:linux
```

These produce NSIS/AppImage output below `apps/desktop/release` on a supported packaging host. To check unpacked
Windows packaging without creating an installer:

```text
npm run package:dir
```

Builds go to `apps/desktop/build` and `packages/worker-client/dist`; dependencies and generated outputs are ignored.
The Node client package has no renderer/Electron dependency. Its own tests run through the module's `npm test`.
Use generated fixtures and a separately staged backend for integration; never point tests at a user's library.

After `npm run build`, `npm run test:duplicate-ui --workspace @audio-library/desktop` exercises Find in a hidden
Electron window. It uses generated reports and a mock worker bridge, not an installed toolkit or a media library.
It covers a Find completing while another page is open, preserving reviewed results during navigation/output edits,
and the absence of saved-result loading controls.
The optional real-worker duplicate check runs the actual main/preload/renderer IPC path with generated FLAC albums:

```text
npm run test:duplicate-worker-ui --workspace @audio-library/desktop -- "C:\Toolkit\AudioLibraryToolkit.exe" "C:\FFmpeg\ffmpeg.exe"
```

It builds an isolated catalog, checks visible groups, verifies that renderer reload restores neither results nor
collection selections, starts a fresh search, and verifies a failed Find preserves the current results and source audio. The runner
removes its temporary reports and isolated Electron profile after the child exits.

`npm run test:configuration-ui --workspace @audio-library/desktop` similarly exercises the full library editor,
grouped format patches, clearing encoder options and configured operation defaults with generated settings. It also
checks compact wide/narrow row geometry, visible source switches, private multi-source Convert/Scan checkboxes,
empty-selection blocking, batch preview/confirmation, asynchronous estimate refresh/stale results, and confirmed
page-scoped draft restoration, including cancellation/errors and explicit-save rules.
`npm run test:notifications-ui --workspace @audio-library/desktop` checks the shared priority alert and notification
drawer at wide/narrow widths: error context and icons, cross-page visibility, click/focus and Escape behavior,
bounded layout, recovery-priority filtering and removal after resolution. It also reloads the renderer to verify saved
notifications reappear with their original connection while the drawer stays closed, then dismisses one and checks
that it is removed from storage. `session-state.test.mjs` covers validation, bounded history, atomic writes, stale
operation markers and invalid-file quarantine. These use generated state, not a backend or real media.
`npm run test:tooltips-ui --workspace @audio-library/desktop` uses the same generated-settings bridge to
exercise contextual help across operation panels and Settings at wide and narrow widths. It checks simulated
hover/focus/click and Escape, viewport placement, control/description associations, and that help neither
toggles options nor saves settings or starts an operation.
`npm run test:duplicate-scale --workspace @audio-library/desktop` checks the same review with generated reports of
25, 100, 300 and 500 groups (2-4 editions per group, 11 tracks per edition, full tag/scan evidence). The benchmark
uses the real background reader, IPC/context bridge and built renderer; only the backend Find completion is mocked.
It fails when Find-to-paint exceeds 3 s, any measured interaction exceeds 100 ms, or loading produces a renderer task,
main event-loop delay or frame gap above 100 ms. It sends compositor wheel gestures through the entire list in both
directions, first collapsed and then with first/middle/last comparisons and evidence expanded. Scrolling must actually
reach the bottom and return to the top, with p95 frame gaps at most 40 ms and worst gaps at most 100 ms.
Chromium reports long tasks only from 50 ms upward; a printed zero means none were observed, not zero work.
The scale check briefly shows unfocused Electron windows so Windows renders real frames and scroll gestures; leave
them unobscured and run on an otherwise idle machine. A virtual display is needed on display-less hosts. These are
regression budgets, not universal hardware guarantees.
For other sizes, run `node test\run-duplicate-scale.mjs "--groups=100,500" --check` in `apps\desktop`.
The parent runner removes generated reports and the isolated Chromium profile from system temp after Electron exits.

The optional client integration check accepts executable paths, not backend source. It creates and removes its own
short FLAC fixture, checks missing-file default reads create no configuration, setup/handshake and non-mutating
repair requests, and verifies launch errors:

```text
npm run test:integration --workspace @audio-library/worker-client -- "C:\Toolkit\AudioLibraryToolkit.exe" "C:\FFmpeg\ffmpeg.exe"
```

From `apps\desktop`, a separate generated-library check exercises sequential conversion preview/execution and scan
for two sources disabled in the saved config, checks estimates, and verifies unchanged source audio/configuration:

```text
node test\source-batch-integration.mjs "C:\Toolkit\AudioLibraryToolkit.exe" "C:\FFmpeg\ffmpeg.exe"
```

After `npm run build`, these optional generated-fixture checks exercise persistent pause/resume:

```text
npm run test:pause-integration --workspace @audio-library/worker-client -- "C:\Toolkit\AudioLibraryToolkit.exe" "C:\FFmpeg\ffmpeg.exe"
npm run test:pause-ui --workspace @audio-library/desktop -- "C:\Toolkit\AudioLibraryToolkit.exe" "C:\FFmpeg\ffmpeg.exe"
```

The client check covers conversion and scan with both policies, repeated pause/resume, a default-sized discovery
batch and complete catalog publication. The Electron check uses the real main process, preload, built renderer and
worker (not a mock bridge) to click Pause/Resume for conversion and scan, recover force-stopped work, and save the
policy. Both isolate job state and use disposable generated audio; the Electron runner removes its isolated profile
after the child exits. No user's settings or media are used.

Before finishing changes, check this module's links, feature acceptance and knowledge using `AGENTS.md`.
The repository-level boundary checker is optional coordination tooling, not a dependency of this module's build.
