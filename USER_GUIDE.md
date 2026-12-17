# Footage Offload: user guide

## Setup
- A USB card reader with the camera card, and a USB backup drive (exFAT or ext4), both on the CardputerZero.
  Tested through a USB-C hub on the left USB-C port. Use a powered hub for a spinning drive.
- Open **Footage Offload** from the launcher. It finds the card (the drive with a `DCIM` folder) and the backup
  drive by itself. Plugging or unplugging either one updates the screen within a few seconds.

## Screen
| Line | Shows |
|---|---|
| CARD | card name, size, filesystem, `read-only` (the app always reads the card read-only); files and size to back up |
| DRIVE | drive name, size, free space; footage goes to `Footage/<day>/` |
| middle | before: how many files are new and how many already backed up. During: file n/total, GB done, MB/s, time left. After: the result |

## Keys
| Key | Does |
|---|---|
| Enter | start the copy (when it says *ready*); after a job, check again |
| R | look for the card and drive again |
| E | eject: unmount card and drive so they can be pulled |
| ESC | during a copy: asks "Stop the copy?"; Enter stops, ESC keeps going |
| hold ESC | quit (a running copy is stopped cleanly first) |

## What to expect
- Each file is copied, re-read from the drive and checked (SHA-256) before it gets its real name. About
  5 MB/s, so 30 GB takes about 1 h 40 min.
- Already backed-up files are skipped, so running it again is quick and safe.
- Card pulled or drive full: the copy stops, nothing half-copied is left, and running it again carries on.
  A file that was being copied starts again from its beginning.
- Same name, different file already on the drive: the new one becomes `name (2).ext`. Nothing is overwritten.
- GoPro `.LRV` and `.THM` files and anything outside `DCIM` are not copied.
- **Done. Safe to remove the card.** (green) means every file is on the drive and checked. Red means keep the card.
- The record of what's backed up is on the drive in `.footage-offload/`. Don't delete it if you want re-runs to
  skip what's already there.
