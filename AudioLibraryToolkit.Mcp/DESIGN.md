# MCP server design

The server is an independently installed, stdio-only MCP client of the toolkit's SQLite catalog, not a worker
protocol extension. It uses no source audio, external AI API or desktop code. `server.py` owns the MCP tool
interface and `catalog.py` owns the versioned schema adapter, fixed queries and read-only connections.

Each call opens the explicitly selected existing file with SQLite `mode=ro`, enables `query_only` and disables
trusted schema, checks schema version and required objects, and queries inside one bounded read transaction.
Windows uses SQLite's `win32-longpath` VFS. SQLite owns WAL and shared-memory coordination; the server does not
copy the main file, set immutable mode, or manipulate journal sidecars. It does not migrate a catalog.

Queries use bound values, a fixed allowlist for grouping dimensions, current-row filtering and explicit active-library
filtering. Track search can explicitly include retained noncurrent rows and reports both file and album status;
these are not past versions of a record. Findings are joined to current files or albums rather than relying on `v_findings`, whose outer joins
also retain rows whose target is no longer current. Track identity is `(library_uid, relative_path)`. Repeated
normalized tags are arrays, and measurement status and extraction-group coverage remain explicit. Inventory
queries `catalog_runs` directly because older v3 `library_status` views may not include a run ID.

Tool input sizes, query time, page sizes, pagination range and response bytes are bounded. Each call is
snapshot-consistent; separate pages may reflect different committed generations. A generation or scan timestamp
helps users understand freshness but does not establish that the source filesystem is unchanged. The MCP host
decides whether to send returned data to an AI service. Descriptive tags and diagnostic text are untrusted.

Tests build disposable v3 and v4 catalogs from the production schema and migration, exercise filtering and
concurrent WAL reads, and start an MCP client against the real stdio server. Schema changes must keep this
adapter compatible or explicitly update its supported-version checks and tests.
