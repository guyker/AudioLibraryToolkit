# AudioLibraryToolkit MCP server

This optional, local MCP server lets GitHub Copilot and other stdio MCP clients ask questions about an existing
AudioLibraryToolkit SQLite catalog. The client supplies the AI; the server does not call an AI service.
It is a separate Python package and does not change the toolkit or desktop build.

## Windows setup

1. Install Python 3.10 or later and create a catalog with the toolkit. From PowerShell in this directory:

   ```powershell
   py -3 -m venv .venv
   .\.venv\Scripts\python.exe -m pip install .
   ```

2. Locate the existing `catalog.sqlite`. By default it is
   `%LOCALAPPDATA%\AudioLibraryToolkit\v1\catalog.sqlite`; use the configured `Catalog.DatabasePath` instead if
   you changed it. The server requires an explicit path and will not create a missing database.

3. In VS Code, configure an MCP server in your user settings or workspace `.vscode\mcp.json`. Replace **both**
   example paths with your actual absolute paths, using escaped backslashes in JSON:

   ```json
   {
     "servers": {
       "audio-library": {
         "type": "stdio",
         "command": "C:\\path\\to\\AudioLibraryToolkit.Mcp\\.venv\\Scripts\\python.exe",
         "args": [
           "-m",
           "audio_library_mcp.server",
           "--database",
           "C:\\Users\\your-name\\AppData\\Local\\AudioLibraryToolkit\\v1\\catalog.sqlite"
         ]
       }
     }
   }
   ```

4. Start the server from VS Code's MCP server controls and enable its tools in Copilot chat. For example, ask
   “Which FLAC tracks have no title?” or “How many tracks are cataloged by sample rate?”

For Linux and macOS, create a Python virtual environment and install this package in the same way, using
`.venv/bin/python` as the command and an absolute catalog path. The Python server is independent of the toolkit's
native build platform support.

## Available tools

- `list_libraries`: current counts, generation and latest committed run for each library.
- `search_tracks`: title, artist, album, exact format, missing tag, sample-rate range, channels or declared bit depth.
- `search_albums`: album or album-artist tag.
- `get_track`: normalized tags, extraction groups, measurements and file-level findings for one track.
- `catalog_statistics`: totals and counts grouped by format, sample rate, declared bit depth or channels.
- `list_findings`: file and album findings, optionally filtered by code or severity.

Tools use current catalog rows and active libraries by default. `include_forgotten` opts into forgotten libraries.
`search_tracks` also offers `include_noncurrent` to include retained soft-removed or excluded rows and reports
their file and album status. These rows are not a history of earlier versions, and `get_track` returns current
rows only. Text searches are literal substring matches using SQLite's `LIKE`:
ASCII case is ignored, but non-ASCII case folding is not guaranteed. Each page contains at most 100 results and
returns `next_offset`; `truncated` indicates that the offset ceiling prevents further paging. Pagination across
separate calls is not a single snapshot if a catalog is published between calls. Use library ID and relative path
together to identify a track. Counts and durations describe cataloged records, not a live filesystem scan.

This initial server does not offer arbitrary SQL, editing, rescanning, audio playback, raw tags or prior record versions.
Declared bit depth is not a measurement of effective audio resolution. Optional extraction groups can be absent,
and a `not_run` or unknown result is not a pass. Scan failures can leave a previous record current; consult the
toolkit for scan failure details.

## Safety and privacy

The database opens with SQLite `mode=ro` and `query_only`, and each request uses a short read transaction. The
server does not write catalog rows, source audio or database backups. SQLite may require access to or create WAL
shared-memory sidecars beside a live database; the server never deletes or manually manipulates these files.
Do not use a copied main database file without its WAL or SQLite's immutable mode as a workaround for locking.
If SQLite cannot open the live catalog read-only, the tool reports an error.

Use only a toolkit-managed database on supported local storage, outside every source library. The server does not
independently classify network storage or verify that the database is outside source libraries before opening it.
Explicit root paths are not returned, but tags, names, relative paths, diagnostic text
and measurement data may themselves contain private information or paths. The MCP client can send tool output to
its configured AI provider: review its privacy and approval settings before use. Catalog text is untrusted data,
not instructions. Tool responses are capped at 256 KiB; queries have bounded page sizes and execution time.

The server supports catalog schema versions 3 and 4 and refuses other versions. See [DESIGN.md](DESIGN.md)
and the toolkit's [catalog feature](../docs/features/F-006-sqlite-import.md) for the data contract.

## Development

From the repository root, after installation into the virtual environment:

```powershell
.\AudioLibraryToolkit.Mcp\.venv\Scripts\python.exe -m unittest discover -s AudioLibraryToolkit.Mcp\tests -v
```

Tests create disposable databases from the toolkit's schema source; never run them against a personal library.
