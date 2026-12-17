/*
 * SPDX-License-Identifier: MIT
 */

#include "storage.h"

#include "logger.h"
#include "privileged.h"

#include <cstdlib>

#include <sys/stat.h>
#include <sys/statvfs.h>

namespace platform {
namespace {

constexpr const char* kUdisksctl = "/usr/bin/udisksctl";

bool is_dir(const std::string& path) {
    struct stat st{};
    return ::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

// Fills the fields that need the volume mounted.
void inspect(model::Volume& v) {
    if (v.mountpoint.empty()) return;
    v.read_only = mount_is_read_only(v.mountpoint);
    v.has_dcim = is_dir(v.mountpoint + "/DCIM");  // a lookup only; nothing is read or written
    v.has_state = is_dir(v.mountpoint + "/.footage-offload");
    v.free_bytes = refresh_free_bytes(v.mountpoint);
}

#if !USE_DESKTOP
std::string lsblk_json() {
    const auto r = capture({"/usr/bin/lsblk", "-J", "-b", "-o",
                            "NAME,PATH,TYPE,TRAN,RM,RO,FSTYPE,LABEL,UUID,SIZE,MOUNTPOINT,MODEL,SERIAL"});
    return r.ok() ? r.output : std::string();
}

std::string mountpoint_of(const std::string& device) {
    const auto r = capture({"/usr/bin/findmnt", "-n", "-o", "TARGET", "-S", device});
    if (!r.ok()) return {};
    const auto nl = r.output.find('\n');
    return nl == std::string::npos ? r.output : r.output.substr(0, nl);
}

bool udisks_mount(model::Volume& v, bool read_only, std::string* error) {
    std::vector<std::string> argv = {kUdisksctl, "mount", "-b", v.device, "--no-user-interaction"};
    if (read_only) {
        argv.push_back("-o");
        argv.push_back("ro");
    }
    const auto r = capture(argv);
    if (!r.ok()) {
        if (error) *error = "cannot mount " + v.display_name() + ": " + (r.output.empty() ? r.error : r.output);
        return false;
    }
    v.mountpoint = mountpoint_of(v.device);
    LOG_INFO("mounted {} at {} ({})", v.device, v.mountpoint, read_only ? "read-only" : "read-write");
    return !v.mountpoint.empty();
}

bool udisks_unmount(const model::Volume& v, std::string* error) {
    const auto r = capture({kUdisksctl, "unmount", "-b", v.device, "--no-user-interaction"});
    if (!r.ok()) {
        if (error) *error = "cannot unmount " + v.display_name() + ": " + (r.output.empty() ? r.error : r.output);
        return false;
    }
    LOG_INFO("unmounted {}", v.device);
    return true;
}
#endif

} // namespace

bool mount_is_read_only(const std::string& mountpoint) {
    struct statvfs fs{};
    return ::statvfs(mountpoint.c_str(), &fs) == 0 && (fs.f_flag & ST_RDONLY);
}

int64_t refresh_free_bytes(const std::string& mountpoint) {
    struct statvfs fs{};
    if (::statvfs(mountpoint.c_str(), &fs) != 0) return -1;
    return static_cast<int64_t>(fs.f_bavail) * static_cast<int64_t>(fs.f_frsize);
}

#if USE_DESKTOP

std::string usb_device_signature() {
    const char* card = std::getenv("FO_SIM_CARD");
    const char* drive = std::getenv("FO_SIM_DRIVE");
    return std::string(card && is_dir(card) ? card : "-") + "|" + (drive && is_dir(drive) ? drive : "-");
}

StorageState scan_storage() {
    StorageState state;
    state.simulated = true;
    const char* card = std::getenv("FO_SIM_CARD");
    const char* drive = std::getenv("FO_SIM_DRIVE");
    if (card && is_dir(card)) {
        model::Volume v;
        v.device = "/dev/sim-card";
        v.fstype = "exfat";
        v.uuid = "SIM-CARD";
        v.mountpoint = card;
        inspect(v);
        v.size = 64000000000ull;
        state.volumes.push_back(v);
    }
    if (drive && is_dir(drive)) {
        model::Volume v;
        v.device = "/dev/sim-drive";
        v.fstype = "exfat";
        v.uuid = "SIM-DRIVE";
        v.label = "Backup";
        v.mountpoint = drive;
        inspect(v);
        v.size = 256000000000ull;
        state.volumes.push_back(v);
    }
    state.choice = model::choose_volumes(state.volumes);
    return state;
}

bool make_writable(model::Volume&, std::string*) { return true; }
bool unmount_volume(const model::Volume& v, std::string*) {
    LOG_INFO("simulator: would unmount {}", v.device);
    return true;
}

#else

std::string usb_device_signature() {
    const auto r = capture({"/usr/bin/lsblk", "-n", "-r", "-o", "PATH,TRAN,FSTYPE,UUID,SIZE"});
    return r.ok() ? r.output : std::string();
}

StorageState scan_storage() {
    StorageState state;
    std::string error;
    if (!model::parse_usb_volumes(lsblk_json(), &state.volumes, &error)) {
        state.error = error;
        return state;
    }
    for (auto& v : state.volumes) {
        // Something we haven't seen mounted: mount it read-only to look inside. Never read-write here.
        if (v.mountpoint.empty() && !udisks_mount(v, true, &error)) {
            LOG_WARN("{}", error);
            continue;
        }
        inspect(v);
        if (v.has_dcim && !v.read_only) {
            // A camera card the desktop mounted read-write: remount it read-only before anything reads it.
            LOG_INFO("{} is a camera card mounted read-write; remounting read-only", v.device);
            if (!udisks_unmount(v, &error) || !udisks_mount(v, true, &error)) {
                state.error = "could not make the card read-only (" + error + "). Not touching it.";
                v.mountpoint = mountpoint_of(v.device);
            }
            inspect(v);
        }
    }
    state.choice = model::choose_volumes(state.volumes);
    if (state.choice.card >= 0 && !state.volumes[state.choice.card].read_only && state.error.empty())
        state.error = "the card is not mounted read-only. Not touching it.";
    return state;
}

bool make_writable(model::Volume& v, std::string* error) {
    if (!v.mountpoint.empty() && !mount_is_read_only(v.mountpoint)) return true;
    if (!v.mountpoint.empty() && !udisks_unmount(v, error)) return false;
    if (!udisks_mount(v, false, error)) return false;
    inspect(v);
    if (v.read_only) {
        if (error) *error = v.display_name() + " mounted read-only (filesystem errors?)";
        return false;
    }
    return true;
}

bool unmount_volume(const model::Volume& v, std::string* error) {
    if (v.mountpoint.empty()) return true;
    return udisks_unmount(v, error);
}

#endif

} // namespace platform
