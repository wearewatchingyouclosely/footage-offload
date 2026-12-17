/*
 * SPDX-License-Identifier: MIT
 *
 * USB volumes as `lsblk -J -b -o NAME,PATH,TYPE,TRAN,RM,RO,FSTYPE,LABEL,UUID,SIZE,MOUNTPOINT,MODEL,SERIAL`
 * reports them, and the rule for which one is the camera card and which the backup drive. Pure: the platform
 * layer runs lsblk/udisksctl and fills in what it finds on each mounted volume.
 */

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace model {

struct Volume {
    std::string device;      // /dev/sdb1
    std::string disk;        // /dev/sdb
    std::string fstype;      // exfat, vfat, ext4...
    std::string uuid;
    std::string label;
    std::string model;       // of the disk: "SD/MMC/MS/MSPRO", "SanDisk 3.2Gen1"
    std::string serial;      // of the disk
    uint64_t size = 0;
    std::string mountpoint;  // empty if not mounted
    // Filled in by the platform layer once the volume is mounted:
    bool read_only = false;  // the mount is read-only
    bool has_dcim = false;   // a DCIM/ folder at the root: a camera card
    bool has_state = false;  // a .footage-offload/ folder: a drive we backed up to before
    int64_t free_bytes = -1;

    // Card id for the manifest: the filesystem UUID (exFAT/FAT volume serial), else disk serial + partition.
    std::string id() const;
    // What to show: label, else UUID, else device name.
    std::string display_name() const;
};

// USB partitions (or whole USB disks with a filesystem) with a filesystem we can read. Empty card slots
// (size 0) and swap/LVM/crypto are left out. Returns false and sets error if the JSON can't be read.
bool parse_usb_volumes(const std::string& lsblk_json, std::vector<Volume>* out, std::string* error);

struct VolumeChoice {
    int card = -1;   // index into the list, -1 if none
    int drive = -1;
    std::string note;  // e.g. "2 cards found, using the first"
};

// Card: the first volume with DCIM/. Drive: a non-card volume we used before (has_state), else the one with the
// most free space. A read-only filesystem type is never chosen as the drive.
VolumeChoice choose_volumes(const std::vector<Volume>& volumes);

} // namespace model
