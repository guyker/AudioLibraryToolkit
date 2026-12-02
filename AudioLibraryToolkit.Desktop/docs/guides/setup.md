# Set up the desktop client

Install or build the desktop separately. On first run, open Settings and either choose an AudioLibraryToolkit
executable or use **Discover executable**. Discovery checks standard executable locations and `PATH`; only an
unpackaged development build also probes the repository's `out\build` candidate. It selects only a binary that answers
the worker protocol. The executable can be installed anywhere; backend source is not required.

Choose **Use existing configuration** to edit the backend's config in place, or **Create with backend defaults**
when the resolved file is missing. The backend seeds the editable file from its shipped commented template when
available, without preset library/output paths. Blank Optional configuration file uses the backend's per-user
`config.json`. Reading or validating a missing file creates nothing. Saving edits from a missing-file snapshot creates
a config from built-in defaults and has no prior file to back up; explicit **Create with backend defaults** uses the
commented template when available and refuses to overwrite an existing file. Replacing an existing config keeps a
`.bak` recovery copy. Backend configuration tabs group library paths, scan,
conversion, duplicate, performance and advanced settings. Save validates through the backend, writes only the settings
you changed, preserves comments and unknown keys, and rejects stale edits. Nested settings objects are merged; an edited
list, such as the media directories, is replaced as a whole, so comments inside that list are lost. Reads never create
missing files. **Restore defaults** confirms and resets only the selected page's draft; review and Save to apply.
Other pages' edits stay intact. Library & paths clears the output root and all sources without deleting files;
Backend connection clears its executable/config-file draft paths; Duplicate selection restores its default profiles,
including tuning and protected roots, but keeps current report selections.
FFmpeg/native runtime prerequisites belong
to the toolkit installation; they are not included in the desktop installer.

In **Settings > Library & paths**, add and name source folders, turn on their Enabled switches, set the output root
and save. In Convert audio and Build a catalog, check one or more **Sources for this run**. Initial checks follow
the saved Enabled switches; checking/unchecking is session-only and can temporarily include a disabled library.
Source names and paths share one line. Selected sources show approximate album counts calculated in the background
on load and after source-path edits. This counts audio-containing folders, not actual release metadata; disc folders
may count separately. Unreadable sources show an unavailable estimate with a reason on hover.
Sources run sequentially using the same options. Conversion previews all selected sources before one confirmation;
changing choices requires another preview. Failure or Stop prevents subsequent sources from starting; completed
outputs remain. With no checked source, preview/start is blocked. Repair still allows a manual
source path. Operation forms prefill and send the selected input path. Catalog JSON inputs for
duplicate detection and database import are separate from audio-library paths. An unchanged output root is omitted
from ordinary requests; a changed output override is sent, and the separate Move action sends its required root.
Choose an operation and its configured source or operation-specific input. Conversion/repair require a preview followed by execution confirmation.
For MP3 tag issues, choose resolutions or keep the configured backend policy. **Find duplicate albums** only writes a
report (set an output root or choose a report file, otherwise matches appear only in the logs); it never copies or
deletes albums. In the report, **Open folder** shows one matching album in the file manager and **Open remaining folders** shows
every remaining album of a group, so you can compare editions. To remove unwanted editions, select specific albums (at least one
per group stays unmarked) and confirm **Move selected**: each album is copied and verified under
`<output root>\removed-duplicates`, then removed from the source library. This is the only action that changes a
source library. The report stays visible with moved albums marked; scan the library again to refresh the catalogs.
Use **Move selected in this group** to process one group without moving or clearing selections in other groups.
The global move button still processes all checked albums.
Collapse **Duplicate groups** to hide the whole list, or expand one group at a time. Open **Compare files, tags &
artwork** and choose a direct album pair for side-by-side files; expand **Compare track details** under a track
to see tag differences, empty/missing fields, audio properties and scan-time native tags, artwork descriptors and
integrity evidence. Uncheck **Differences and unknowns only** to show equal fields too. All nested folders are
included: CD/bonus tracks show current metadata by relative path (not additional duplicate-match evidence).
**Artwork & other folder entries** compares external artwork/companion content using SHA-256, with full relative
paths and missing/different/unknown labels. Links are listed but not followed. Details are report snapshots, not live reads;
update the toolkit and rerun Find if an older report has no details. Higher resolution/bitrate is not a quality score.

The status strip reserves two text rows without resizing: estimated overall progress, measured phase counts and elapsed
time above current activity/filename. Conversion and repair also show an inline file bar for files displayed for at
least five seconds when measured encoding or decode progress is available. Hover or keyboard-focus the
details for the full path. **Estimated** is a stage-weighted approximation, not a measure of
remaining time. **Phase ETA** applies only to the current stage. A long decode/copy/verification can keep counts steady while elapsed time changes;
progress is not artificially advanced. Older backends explicitly show unavailable structured progress. Select **View logs**
to open the full operation log over the window (press Escape to close), copy it, or jump to the latest line. Select
**Open in new window** to keep logs in a separate window, for example on a second monitor. Logs do not open by
themselves; after a preview or failure the status message tells you to review them. Both views retain only the latest
200,000 characters of the current or most recent operation, and are cleared when the next operation starts.

If startup fails, verify the executable path and protocol version. If an operation fails, inspect its output/errors
and backend log; do not assume cancellation or failure rolled back completed outputs.

The public [worker protocol v1](https://github.com/guyker/AudioLibraryToolkit/blob/main/docs/api/worker-protocol-v1.md)
defines capabilities and safety semantics.
