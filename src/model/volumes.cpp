/*
 * SPDX-License-Identifier: MIT
 */

#include "volumes.h"

#include "nlohmann/json.hpp"

#include <set>

namespace model {
namespace {

std::string str(const nlohmann::json& j, const char* key) {
    const auto it = j.find(key);
    return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

uint64_t num(const nlohmann::json& j, const char* key) {
    const auto it = j.find(key);
    if (it == j.end()) return 0;
    if (it->is_number_unsigned() || it->is_number_integer()) return it->get<uint64_t>();
    if (it->is_string()) return std::strtoull(it->get<std::string>().c_str(), nullptr, 10);  // older lsblk
    return 0;
}

const std::set<std::string>& readable_fs() {
    static const std::set<std::string> fs = {"exfat", "vfat", "ntfs", "ntfs3", "ext2", "ext3", "ext4", "btrfs", "xfs", "hfsplus"};
    return fs;
}

void add_volume(const nlohmann::json& node, const nlohmann::json& disk, std::vector<Volume>* out) {
    const std::string fstype = str(node, "fstype");
    if (!readable_fs().count(fstype) || num(node, "size") == 0) return;
    Volume v;
    v.device = str(node, "path");
    v.disk = str(disk, "path");
    v.fstype = fstype;
    v.uuid = str(node, "uuid");
    v.label = str(node, "label");
    v.model = str(disk, "model");
    v.serial = str(disk, "serial");
    v.size = num(node, "size");
    v.mountpoint = str(node, "mountpoint");
    out->push_back(v);
}

} // namespace

std::string Volume::id() const {
    if (!uuid.empty()) return uuid;
    std::string part = device.substr(device.find_last_of('/') + 1);
    return "noid-" + (serial.empty() ? std::string("unknown") : serial.substr(0, 24)) + "-" + part;
}

std::string Volume::display_name() const {
    if (!label.empty()) return label;
    if (!uuid.empty()) return uuid;
    return device.substr(device.find_last_of('/') + 1);
}

bool parse_usb_volumes(const std::string& lsblk_json, std::vector<Volume>* out, std::string* error) {
    out->clear();
    const auto j = nlohmann::json::parse(lsblk_json, nullptr, false);
    if (j.is_discarded() || !j.contains("blockdevices") || !j["blockdevices"].is_array()) {
        if (error) *error = "could not read the list of drives (lsblk)";
        return false;
    }
    for (const auto& disk : j["blockdevices"]) {
        if (str(disk, "type") != "disk" || str(disk, "tran") != "usb") continue;
        const auto children = disk.find("children");
        if (children != disk.end() && children->is_array() && !children->empty()) {
            for (const auto& part : *children) add_volume(part, disk, out);
        } else {
            add_volume(disk, disk, out);  // a "superfloppy": filesystem on the whole disk, no partition table
        }
    }
    return true;
}

VolumeChoice choose_volumes(const std::vector<Volume>& volumes) {
    VolumeChoice c;
    int cards = 0;
    for (size_t i = 0; i < volumes.size(); ++i) {
        if (!volumes[i].has_dcim) continue;
        if (c.card < 0) c.card = static_cast<int>(i);
        ++cards;
    }
    if (cards > 1) c.note = std::to_string(cards) + " camera cards found, using " + volumes[c.card].display_name();
    int64_t best_free = -2;
    for (size_t i = 0; i < volumes.size(); ++i) {
        const auto& v = volumes[i];
        if (static_cast<int>(i) == c.card || v.has_dcim || v.mountpoint.empty()) continue;
        if (v.fstype == "hfsplus") continue;  // Linux writes HFS+ only without journaling; not as a backup target
        const bool better = c.drive < 0 || (v.has_state && !volumes[c.drive].has_state) ||
                            (v.has_state == volumes[c.drive].has_state && v.free_bytes > best_free);
        if (better) {
            c.drive = static_cast<int>(i);
            best_free = v.free_bytes;
        }
    }
    return c;
}

} // namespace model
