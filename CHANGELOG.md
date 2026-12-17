# Changelog

Versions follow `project(... VERSION)` in CMakeLists.txt and `version` in app-builder.json (always the same).

## 0.1.0 (2026-12-16)
First release: phase 1, camera card (USB reader) → USB backup drive.
- Finds the card (USB volume with `DCIM/`) and the backup drive; mounts through udisks, no root.
- Remounts the card read-only before reading it (the desktop automounts it read-write).
- Copies `DCIM/` into `Footage/YYYY-MM-DD/`, without GoPro `.LRV`/`.THM`.
- Each file: `.part`, fsync, size check, SHA-256 re-read from the drive, card mtime, `RENAME_NOREPLACE`.
- Manifest and job log on the drive (`.footage-offload/`); re-runs skip what's already backed up.
- Clean stop on card pulled, drive full or ESC; re-run heals. Never overwrites (`name (2).ext`).
- Tested on the device 2026-12-16: card pull mid-file and re-run, 8 files checked with `sha256sum`, 5 MB/s.

Known issues:
- Copy + verify is CPU-bound (~5 MB/s); hashing shares threads with the I/O.
- After the card is pulled, the red result is replaced at once by "no camera card".
- Log lines reach the journal late (stdout is block-buffered).
