/*
 * SPDX-License-Identifier: MIT
 *
 * Runs detection, planning and the copy on one worker thread, and hands the screen a snapshot to draw. No LVGL
 * here: the screen polls snapshot() from a timer on the UI thread.
 */

#pragma once

#include "offload.h"
#include "volumes.h"

#include <atomic>
#include <mutex>
#include <string>
#include <thread>

namespace view {

enum class Stage {
    Detecting,  // looking at USB volumes / mounting
    NoCard,     // no camera card (no DCIM/) found
    NoDrive,    // card found, no backup drive
    Ready,      // card and drive found, plan made
    Copying,
    Finished,   // a job ran; see result
    Ejected,
    Problem,    // detection or planning failed; see message
};

struct Snapshot {
    Stage stage = Stage::Detecting;
    bool have_card = false, have_drive = false;
    model::Volume card, drive;
    model::OffloadPlan plan;   // ok/error, counts (the file lists are not copied into snapshots)
    model::OffloadProgress progress;
    model::OffloadResult result;
    std::string message;       // problem text or a note
    bool simulated = false;
};

class OffloadController {
public:
    OffloadController();
    ~OffloadController();  // cancels a running copy and waits for it to clean up

    void rescan();          // detect + plan, in the background
    void start_copy();      // only from Ready
    void request_cancel();  // stop a running copy
    void eject();           // unmount card and drive
    bool busy() const { return busy_.load(); }
    bool copying() const;
    Snapshot snapshot() const;

    // Rescans if the set of USB devices changed since the last look. Call every few seconds when idle.
    void poll_devices();

private:
    void join_worker();
    void do_scan();
    void do_copy();
    void set_stage(Stage stage, const std::string& message = {});
    model::OffloadOptions options_for(const model::Volume& card, const model::Volume& drive) const;

    mutable std::mutex m_;
    Snapshot snap_;
    std::thread worker_;
    std::atomic<bool> busy_{false};
    std::atomic<bool> cancel_{false};
    std::string last_signature_;
};

} // namespace view
