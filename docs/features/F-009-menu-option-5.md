# F-009: Removed standalone menu option 5

Status: removed

## Behaviour
The former standalone option 5 was removed. The current menu reuses the number for the **More tools** submenu;
current menu behavior is defined by F-008.

## Entry points
- `app/AudioLibraryToolkitMain.cpp#RunLegacyMenu`

## Design and knowledge
- DESIGN: `AudioLibraryToolkit/DESIGN.md` → Entry points

## Acceptance checks
- [ ] The retired standalone option is not a current menu operation.

## Known limitations
- None.
