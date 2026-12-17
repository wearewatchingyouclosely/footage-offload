# Footage Offload

Copies a camera SD card (GoPro MAX first) to a USB backup drive on the CardputerZero, sorted into one folder per
shooting day, and proves every copy before it counts. Keyboard only, 320×170, no network.

Status: **phase 1** (card reader → USB drive), tested on the device 2026-12-16. Later phases: browse the backup
by day, auto-start on card insert, GoPro over USB-C (MTP). See [USER_GUIDE.md](USER_GUIDE.md) for using it.

## What it does
- Finds the camera card (the USB volume with a `DCIM/` folder) and the backup drive (another USB volume; one used
  before wins, else the one with the most free space). It mounts through udisks, no root needed.
- **Never writes to the card.** The desktop automounts every USB stick read-write on insert, so the app
  remounts the card read-only before reading it, and re-checks that just before a copy.
- Copies `DCIM/` into `Footage/YYYY-MM-DD/` on the drive (day from each file's time stamp, device time zone).
  It leaves out GoPro `.LRV` proxies and `.THM` thumbnails.
- Writes each file as `name.part`, flushes it, checks the size, re-reads it from the drive and compares SHA-256,
  sets the card's time stamp, then renames it. A file under its final name is complete.
- Keeps a manifest on the drive (`.footage-offload/manifest.jsonl`: card id, path, size, mtime, where it went,
  SHA-256) and a job log (`.footage-offload/jobs.jsonl`). A re-run skips what is already there and whole.
- Never overwrites: a different file with the same name makes the new one `name (2).ext`.
- Stops cleanly if the card or drive is pulled, the drive fills up, or you press ESC. It removes the partial
  `.part`, and a re-run carries on. A copy that comes out short is redone; a recorded copy found truncated
  later is replaced.
- Refuses to start if the drive isn't a mount point (or is the device's own SD card) or lacks space.

## Hardware
- CardputerZero, stock M5 image (2026-11-19). Tested with a powered USB-C PD hub on the **left USB-C**
  (side switch to the right). On it: a USB card reader and a USB stick.
- Backup drive: exFAT (readable on Windows/Mac) or ext4. FAT32 can't hold GoPro's 4 GB chapters, so the app
  refuses files over 4 GB on FAT32.
- Bus power on battery alone was **not tested**. Use a powered hub for a spinning drive.

## Build
Same setup as [All Apps](https://github.com/wearewatchingyouclosely/allapps) (from the CardputerZero Template): CMake presets, LVGL 9.5 fetched, the CardputerZero BSP sysroot
in `.cache/sdk_bsp-src`.

```bash
cmake --preset linux-x86-64 && cmake --build build/linux-x86-64 --config Debug   # simulator + tests
./build/linux-x86-64/Debug/footage-offload_tests                                 # engine tests (as a normal user)
cmake --workflow --preset cp0-cross-package                                      # dist/footage-offload_*_arm64.deb
```

Simulator: point `FO_SIM_CARD` and `FO_SIM_DRIVE` at two folders (the card folder needs a `DCIM/`), then run
`build/linux-x86-64/Debug/footage-offload`. In the simulator the drive doesn't have to be a mount point.

## Layout
| Path | What |
|---|---|
| `src/model/offload.*` | the engine: scan, plan, copy, verify, rename, manifest. No LVGL, no mounting |
| `src/model/manifest.*`, `sha256.*`, `fs_util.*` | append-only manifest, SHA-256, small helpers |
| `src/model/volumes.*` | `lsblk` JSON → USB volumes; which is the card, which the drive |
| `src/platform/storage.*` | udisks mount/unmount, read-only remount of the card, free space |
| `src/view/offload_controller.*` | worker thread: detect → plan → copy; snapshots for the screen |
| `src/view/home_screen.*` | the LVGL screen and keys |
| `tests/test_offload.cpp` | engine tests: folder "card", folder "drive"; the card is made read-only and fingerprinted |

## Problems met
- pcmanfm automounts USB volumes **read-write** on insert. The app remounts the card
  read-only. Turning off the desktop automount would close the gap fully; not done (it's a device change).
- `udisksctl mount` is refused over SSH (`NotAuthorizedCanObtain`) but works from the launcher's session. To
  test over SSH, run it via `systemd-run --user --wait --pipe ...` with `XDG_RUNTIME_DIR=/run/user/1000`.

## Demo video
`screenshots/2026-12-16_device_demo_IMG_7544.mp4`: phone video of the real device running 0.1.0 with the USB-C hub
(19.7 s, 720p, 6.4 MB, no location metadata). The store's first-release review needs a phone video like this
(a framebuffer capture is not accepted). Kept out of git (`.gitignore`).
