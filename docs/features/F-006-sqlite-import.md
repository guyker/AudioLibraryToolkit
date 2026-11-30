# F-006: Import JSON metadata into SQLite

Status: active

## Behaviour
Imports schema-v2 catalog JSON into `OutDirectory/catalog-sqlite/<name>/catalog-v2.sqlite` (`PRAGMA user_version=2`). The database
uses normalized searchable tags and source-scoped raw tags, plus file properties, pictures, chapters, measurements,
findings, and queryable AI-facing schema documentation. File identity is `(library_id, relative_path)`, where the
library root is carried by each album JSON object. Re-imports update existing file rows without duplication and
remove tracks missing from albums included in the import; albums absent from the import remain untouched. All JSON
batches for a menu library or the complete CLI directory import share one transaction and roll back together on
failure. The old `.db` file is never migrated, overwritten, or deleted; incompatible files at the new catalog path
are rejected without modification. The destination must be outside the recorded source library.
Manifest-marked scans validate the complete batch set, batch hashes, and referenced metadata archives before import.
Split albums are validated and reassembled before import; incomplete or inconsistent fragments fail before database writes.
Legacy batches without a manifest ID remain readable.
Live progress separates loading/validation, staged record processing and checkpoint/publication. Record counts include
unchanged rows and are not committed/published counts; the final successful result remains authoritative (F-010/F-012).

Menu option 4 reads option 2's `catalog-json/<mediaName>` directory. It can read the previous `<root>/<mediaName>`
scan directory with a warning only when the current library catalog directory is absent. Empty or corrupt current
catalogs never trigger fallback. Old database locations are not migrated or modified; a first import at the new
`catalog-sqlite` location creates a new database.

## Entry points
- `AudioLibraryToolkit db import <json dir> [--output-dir]` → `app/AudioLibraryToolkitMain.cpp#ImportJsonDirectoryToDatabase`
- Menu option 4 → `app/AudioLibraryToolkitMain.cpp#ExportJSONToDB`
- `catalog/AlbumCollection.cpp#AlbumCollection::ExportToDatabase`, `catalog/CatalogDatabase.cpp#CatalogDatabase::Import`

## Design and knowledge
- DESIGN: `AudioLibraryToolkit/DESIGN.md` → Database import; Output-directory anchoring; Files and schemas (SQLite catalog
  schema v2)
- K-042 SQLite long-path VFS; K-040 library-relative file identity; K-050 complete album fragments;
  K-065 operation layout and legacy catalog compatibility

## Acceptance checks
- [ ] Imported files have stable `(library_id, relative_path)` identity; re-import does not duplicate rows.
- [ ] Menu and CLI write `catalog-sqlite/<library-name>/catalog-v2.sqlite`; menu imports consume option 2's new scan location.
- [ ] Tracks removed from an imported album disappear while albums absent from the import remain untouched.
- [ ] A failed import rolls back all album and child-row changes.
- [ ] Every table/view and column has a `schema_docs` entry and schema v2 AI guide metadata exists.
- [ ] Every finding code has an `enum_docs` entry, and each table/view DDL carries an inline interpretation comment.
- [ ] Non-ASCII and >260-character database paths open on Windows.
- [ ] CLI import through a directory alias uses the supplied directory name for its output, with or without a trailing separator.
- [ ] An incompatible catalog database is refused without modification; the old `.db` remains untouched.
- [ ] Import into the recorded source library is rejected before creating the database.
- [ ] Re-importing analysis records updates the scan tier and both available SHA-256 projections.
- [ ] An incomplete split album is rejected without changing the existing database.
- [ ] Missing, extra, or modified manifest-marked batches and missing/corrupt referenced archives are rejected without changing the database.

## Known limitations
- Only schema-v2 catalog JSON is accepted; legacy JSON must be regenerated with `scan`.
