/*
 * SPDX-License-Identifier: MIT
 *
 * Finding and mounting the camera card and the backup drive, without root: udisks allows mounts for the
 * launcher's session (verified 2026-12-16, learn/07_USB_STORAGE.md).
 *
 * The desktop automounter (pcmanfm) mounts every USB partition read-write on insert. scan_storage() remounts a
 * camera card read-only before anything reads it. A volume we mount ourselves is mounted read-only; the drive
 * becomes writable only when a copy starts (make_writable).
 *
 * Simulator (USE_DESKTOP): FO_SIM_CARD and FO_SIM_DRIVE name two folders that stand in for the card and drive.
 */

#pragma once

#include "volumes.h"

#include <string>
#include <vector>

namespace platform {

struct StorageState {
    std::vector<model::Volume> volumes;
    model::VolumeChoice choice;
    std::string error;       // a step that failed (e.g. the card could not be made read-only)
    bool simulated = false;  // folders, not mounts: the engine must not insist on a mount point
};

// The set of USB block devices right now, as one string: cheap to poll and compare.
std::string usb_device_signature();

StorageState scan_storage();
bool make_writable(model::Volume& volume, std::string* error);
bool unmount_volume(const model::Volume& volume, std::string* error);
bool mount_is_read_only(const std::string& mountpoint);
int64_t refresh_free_bytes(const std::string& mountpoint);

} // namespace platform
