/*
 * SPDX-License-Identifier: MIT
 */

#include "offload_controller.h"

#include "fs_util.h"
#include "logger.h"
#include "storage.h"

namespace view {

namespace {
// The engine's plan carries full file lists; the screen only needs the counts.
model::OffloadPlan counts_only(const model::OffloadPlan& p) {
    model::OffloadPlan c;
    c.ok = p.ok;
    c.error = p.error;
    c.source_dir = p.source_dir;
    c.known = p.known + p.adopt.size();
    c.todo_bytes = p.todo_bytes;
    c.all_bytes = p.all_bytes;
    c.free_bytes = p.free_bytes;
    c.manifest_bad_lines = p.manifest_bad_lines;
    c.all.resize(p.all.size());    // sizes only matter for the counts
    c.todo.resize(p.todo.size());
    return c;
}
} // namespace

OffloadController::OffloadController() = default;

OffloadController::~OffloadController() {
    cancel_ = true;
    join_worker();
}

void OffloadController::join_worker() {
    if (worker_.joinable()) worker_.join();
}

bool OffloadController::copying() const {
    std::lock_guard<std::mutex> lock(m_);
    return snap_.stage == Stage::Copying;
}

Snapshot OffloadController::snapshot() const {
    std::lock_guard<std::mutex> lock(m_);
    return snap_;
}

void OffloadController::set_stage(Stage stage, const std::string& message) {
    std::lock_guard<std::mutex> lock(m_);
    snap_.stage = stage;
    snap_.message = message;
}

model::OffloadOptions OffloadController::options_for(const model::Volume& card, const model::Volume& drive) const {
    model::OffloadOptions o;
    o.source_root = card.mountpoint;
    o.card_id = card.id();
    o.card_label = card.label;
    o.dest_root = drive.mountpoint;
    o.require_mount_point = !snap_.simulated;
    return o;  // defaults: Footage/{day}, SHA-256 verify, DCIM only, no LRV/THM, 2 MiB x 4 chunks
}

void OffloadController::rescan() {
    if (busy_.exchange(true)) return;
    join_worker();
    worker_ = std::thread([this] {
        do_scan();
        busy_ = false;
    });
}

void OffloadController::poll_devices() {
    if (busy_) return;
    const std::string sig = platform::usb_device_signature();
    if (sig == last_signature_) return;
    LOG_INFO("USB devices changed, rescanning");
    rescan();
}

void OffloadController::do_scan() {
    set_stage(Stage::Detecting);
    last_signature_ = platform::usb_device_signature();
    auto storage = platform::scan_storage();
    {
        std::lock_guard<std::mutex> lock(m_);
        snap_.simulated = storage.simulated;
        snap_.have_card = storage.choice.card >= 0;
        snap_.have_drive = storage.choice.drive >= 0;
        if (snap_.have_card) snap_.card = storage.volumes[storage.choice.card];
        if (snap_.have_drive) snap_.drive = storage.volumes[storage.choice.drive];
        snap_.plan = {};
    }
    // The signature can change because we remounted something ourselves; take a fresh one after scanning.
    last_signature_ = platform::usb_device_signature();
    if (!storage.error.empty()) {
        set_stage(Stage::Problem, storage.error);
        return;
    }
    Snapshot s = snapshot();
    if (!s.have_card) {
        set_stage(Stage::NoCard, storage.volumes.empty() ? "" : std::to_string(storage.volumes.size()) + " USB drive(s), none with a DCIM folder");
        return;
    }
    if (!s.have_drive) {
        set_stage(Stage::NoDrive, storage.choice.note);
        return;
    }
    model::Offloader offloader(options_for(s.card, s.drive));
    const auto plan = offloader.plan();
    {
        std::lock_guard<std::mutex> lock(m_);
        snap_.plan = counts_only(plan);
    }
    if (!plan.ok) {
        set_stage(Stage::Problem, plan.error);
        return;
    }
    LOG_INFO("plan: {} files on card, {} new ({}), {} already backed up, {} free", plan.all.size(), plan.todo.size(),
             model::human_bytes(plan.todo_bytes), plan.known + plan.adopt.size(),
             model::human_bytes(plan.free_bytes > 0 ? static_cast<uint64_t>(plan.free_bytes) : 0));
    set_stage(Stage::Ready, storage.choice.note);
}

void OffloadController::start_copy() {
    {
        std::lock_guard<std::mutex> lock(m_);
        if (snap_.stage != Stage::Ready) return;
    }
    if (busy_.exchange(true)) return;
    join_worker();
    cancel_ = false;
    {
        std::lock_guard<std::mutex> lock(m_);
        snap_.stage = Stage::Copying;
        snap_.progress = {};
        snap_.result = {};
        snap_.message.clear();
    }
    worker_ = std::thread([this] {
        do_copy();
        busy_ = false;
    });
}

void OffloadController::do_copy() {
    Snapshot s = snapshot();
    std::string error;
    // The card must still be read-only, and the drive must now be writable.
    if (!platform::mount_is_read_only(s.card.mountpoint) && !s.simulated) {
        set_stage(Stage::Problem, "the card is no longer mounted read-only. Not copying.");
        return;
    }
    if (!platform::make_writable(s.drive, &error)) {
        set_stage(Stage::Problem, error);
        return;
    }
    {
        std::lock_guard<std::mutex> lock(m_);
        snap_.drive = s.drive;
    }
    model::Offloader offloader(options_for(s.card, s.drive));
    LOG_INFO("copy start: card {} ({}) -> {}", s.card.id(), s.card.mountpoint, s.drive.mountpoint);
    const auto result = offloader.run(
        [this](const model::OffloadProgress& p) {
            std::lock_guard<std::mutex> lock(m_);
            snap_.progress = p;
        },
        &cancel_);
    LOG_INFO("copy {}: {} copied ({}), {} skipped, {} failed, {} retried, {} healed, {:.0f} s; {}",
             model::status_name(result.status), result.copied, model::human_bytes(result.bytes_copied), result.skipped,
             result.failed, result.retried, result.healed, result.seconds, result.error);
    std::lock_guard<std::mutex> lock(m_);
    snap_.result = result;
    snap_.drive.free_bytes = platform::refresh_free_bytes(snap_.drive.mountpoint);
    snap_.stage = Stage::Finished;
}

void OffloadController::request_cancel() { cancel_ = true; }

void OffloadController::eject() {
    if (busy_.exchange(true)) return;
    join_worker();
    worker_ = std::thread([this] {
        Snapshot s = snapshot();
        std::string error, all_errors;
        if (s.have_card && !platform::unmount_volume(s.card, &error)) all_errors += error + " ";
        if (s.have_drive && !platform::unmount_volume(s.drive, &error)) all_errors += error;
        last_signature_ = platform::usb_device_signature();
        {
            std::lock_guard<std::mutex> lock(m_);
            snap_.have_card = snap_.have_drive = false;
        }
        set_stage(all_errors.empty() ? Stage::Ejected : Stage::Problem, all_errors);
        busy_ = false;
    });
}

} // namespace view
