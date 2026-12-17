/*
 * SPDX-License-Identifier: MIT
 */

#include "home_screen.h"

#include "fs_util.h"
#include "launcher_style.h"
#include "linux_input.h"
#include "logger.h"

#include <cstdio>
#include <string>

namespace view {
namespace {

constexpr uint32_t kCyan = 0x4FC3F7;

lv_obj_t* label(lv_obj_t* parent, const lv_font_t* font, uint32_t color, int x, int y, int w) {
    auto* l = lv_label_create(parent);
    lv_label_set_text(l, "");
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_set_pos(l, x, y);
    lv_obj_set_width(l, w);
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);  // one line each; long text ends in "..."
    return l;
}

void set_text(lv_obj_t* l, const std::string& text, uint32_t color) {
    lv_label_set_text(l, text.c_str());
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
}

std::string gb(uint64_t bytes) { return model::human_bytes(bytes); }

std::string duration(double seconds) {
    const long s = static_cast<long>(seconds + 0.5);
    char text[32];
    if (s >= 3600) std::snprintf(text, sizeof(text), "%ld h %02ld min", s / 3600, (s % 3600) / 60);
    else if (s >= 60) std::snprintf(text, sizeof(text), "%ld min %02ld s", s / 60, s % 60);
    else std::snprintf(text, sizeof(text), "%ld s", s);
    return text;
}

std::string rate(double bytes_per_second) {
    char text[32];
    std::snprintf(text, sizeof(text), "%.1f MB/s", bytes_per_second / 1e6);
    return text;
}

std::string basename_of(const std::string& rel) {
    const auto slash = rel.find_last_of('/');
    return slash == std::string::npos ? rel : rel.substr(slash + 1);
}

} // namespace

HomeScreen::~HomeScreen() {
    platform::clear_global_key_listener(key_listener, this);
    if (timer_) lv_timer_delete(timer_);
}

void HomeScreen::build() {
    screen_ = lv_obj_create(nullptr);
    lv_obj_remove_flag(screen_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(screen_, lv_color_hex(kBlack), 0);
    lv_obj_set_style_bg_opa(screen_, LV_OPA_COVER, 0);

    auto* title = label(screen_, &lv_font_montserrat_16, kTitleYellow, 6, 1, 170);
    lv_label_set_text(title, "Footage Offload");
    state_ = label(screen_, &lv_font_montserrat_12, kTextGrey, 176, 4, 138);
    lv_obj_set_style_text_align(state_, LV_TEXT_ALIGN_RIGHT, 0);

    auto* card_tag = label(screen_, &lv_font_montserrat_10, kTextGrey, 6, 25, 40);
    lv_label_set_text(card_tag, "CARD");
    card_name_ = label(screen_, &lv_font_montserrat_14, kTextWhite, 46, 22, 268);
    card_info_ = label(screen_, &lv_font_montserrat_12, kTextGrey, 46, 39, 268);

    auto* drive_tag = label(screen_, &lv_font_montserrat_10, kTextGrey, 6, 61, 40);
    lv_label_set_text(drive_tag, "DRIVE");
    drive_name_ = label(screen_, &lv_font_montserrat_14, kTextWhite, 46, 58, 268);
    drive_info_ = label(screen_, &lv_font_montserrat_12, kTextGrey, 46, 75, 268);

    bar_ = lv_bar_create(screen_);
    lv_obj_set_pos(bar_, 6, 96);
    lv_obj_set_size(bar_, 308, 8);
    lv_bar_set_range(bar_, 0, 1000);
    lv_obj_set_style_bg_color(bar_, lv_color_hex(kPanelGrey), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(bar_, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(bar_, lv_color_hex(kKeyGreen), LV_PART_INDICATOR);
    lv_obj_set_style_radius(bar_, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(bar_, 2, LV_PART_INDICATOR);

    line1_ = label(screen_, &lv_font_montserrat_14, kTextWhite, 6, 110, 308);
    line2_ = label(screen_, &lv_font_montserrat_12, kTextGrey, 6, 129, 308);

    footer_ = label(screen_, &lv_font_montserrat_10, kTextGrey, 6, 155, 308);
    lv_label_set_recolor(footer_, true);

    lv_screen_load(screen_);
    platform::set_global_key_listener(key_listener, this);
    timer_ = lv_timer_create(on_timer, 200, this);
    controller_.rescan();
    refresh();
}

void HomeScreen::on_timer(lv_timer_t* timer) {
    auto* self = static_cast<HomeScreen*>(lv_timer_get_user_data(timer));
    const uint32_t now = lv_tick_get();
    // Notice cards and drives being plugged in or out (cheap lsblk), only while nothing is running.
    if (!self->controller_.busy() && now - self->last_poll_ > 2500) {
        self->last_poll_ = now;
        const auto stage = self->controller_.snapshot().stage;
        if (stage != Stage::Copying && stage != Stage::Ejected) self->controller_.poll_devices();
    }
    self->refresh();
}

void HomeScreen::toast(const char* text) {
    set_text(footer_, text, kHiddenOrange);
    toast_until_ = lv_tick_get() + 2000;
}

void HomeScreen::refresh() {
    const Snapshot s = controller_.snapshot();

    // Card and drive lines
    if (s.have_card) {
        set_text(card_name_, s.card.display_name() + "  " + gb(s.card.size) + " " + s.card.fstype +
                                 (s.card.read_only ? "  read-only" : ""), kTextWhite);
        if (s.plan.ok || !s.plan.all.empty())
            set_text(card_info_, std::to_string(s.plan.all.size()) + " files, " + gb(s.plan.all_bytes) +
                                     "  (DCIM, no LRV/THM)", kTextGrey);
        else set_text(card_info_, s.card.model, kTextGrey);
    } else {
        set_text(card_name_, s.stage == Stage::Detecting ? "looking..." : "no camera card", kTextGrey);
        set_text(card_info_, s.stage == Stage::NoCard ? "insert a card with a DCIM folder" : "", kTextGrey);
    }
    if (s.have_drive) {
        set_text(drive_name_, s.drive.display_name() + "  " + gb(s.drive.size) + " " + s.drive.fstype, kTextWhite);
        std::string info = s.drive.free_bytes >= 0 ? gb(static_cast<uint64_t>(s.drive.free_bytes)) + " free" : "";
        if (s.plan.ok) info += "  -> Footage/{day}";
        set_text(drive_info_, info, kTextGrey);
    } else {
        set_text(drive_name_, s.stage == Stage::Detecting ? "looking..." : "no backup drive", kTextGrey);
        set_text(drive_info_, s.stage == Stage::NoDrive ? "plug in a USB drive (exFAT or ext4)" : "", kTextGrey);
    }

    // Progress area and state
    const char* hints = "#31CE31 R# rescan   #31CE31 E# eject   hold #31CE31 ESC# quit";
    switch (s.stage) {
        case Stage::Detecting:
            set_text(state_, "detecting", kTextGrey);
            lv_obj_add_flag(bar_, LV_OBJ_FLAG_HIDDEN);
            set_text(line1_, "Looking for the card and the drive...", kTextGrey);
            set_text(line2_, "", kTextGrey);
            break;
        case Stage::NoCard:
        case Stage::NoDrive:
        case Stage::Ejected:
            set_text(state_, s.stage == Stage::Ejected ? "ejected" : "waiting", kTextGrey);
            lv_obj_add_flag(bar_, LV_OBJ_FLAG_HIDDEN);
            set_text(line1_, s.stage == Stage::Ejected ? "Safe to remove the card and drive." : "", kKeyGreen);
            set_text(line2_, s.message, kTextGrey);
            break;
        case Stage::Ready: {
            set_text(state_, "ready", kKeyGreen);
            lv_obj_add_flag(bar_, LV_OBJ_FLAG_HIDDEN);
            const size_t todo = s.plan.todo.size();
            if (todo) {
                set_text(line1_, std::to_string(todo) + " new to copy, " + gb(s.plan.todo_bytes), kTextWhite);
                set_text(line2_, std::to_string(s.plan.known) + " already backed up.  Verify: SHA-256", kTextGrey);
                hints = "#31CE31 Enter# copy   #31CE31 R# rescan   #31CE31 E# eject   hold #31CE31 ESC# quit";
            } else {
                set_text(line1_, "Everything on this card is backed up.", kKeyGreen);
                set_text(line2_, std::to_string(s.plan.known) + " files already on the drive", kTextGrey);
            }
            break;
        }
        case Stage::Copying: {
            const auto& p = s.progress;
            set_text(state_, p.phase == model::Phase::Verifying ? "verifying" : p.phase == model::Phase::Scanning ? "scanning" : "copying", kCyan);
            lv_obj_remove_flag(bar_, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_style_bg_color(bar_, lv_color_hex(kKeyGreen), LV_PART_INDICATOR);
            // Bar: each file is copied, then re-read to verify; both passes count, so the bar doesn't sit at
            // 100% during the last verify. bytes_done holds finished files plus the current file's copy pass.
            const bool verifying = p.phase == model::Phase::Verifying;
            const double finished = static_cast<double>(p.bytes_done) - static_cast<double>(verifying ? p.file_size : p.file_done);
            const double current = verifying ? static_cast<double>(p.file_size + p.file_done) : static_cast<double>(p.file_done);
            const double frac = p.bytes_total ? (2 * finished + current) / (2.0 * static_cast<double>(p.bytes_total)) : 0;
            lv_bar_set_value(bar_, static_cast<int32_t>(std::min(1.0, std::max(0.0, frac)) * 1000), LV_ANIM_OFF);
            if (p.files_total) {
                set_text(line1_, std::to_string(p.file_index) + "/" + std::to_string(p.files_total) + "  " +
                                     basename_of(p.current), kTextWhite);
                std::string l2 = gb(p.bytes_done) + " of " + gb(p.bytes_total);
                if (p.bytes_per_second > 0) {
                    l2 += "   " + rate(p.bytes_per_second);
                    l2 += "   " + duration(static_cast<double>(p.bytes_total - p.bytes_done) / p.bytes_per_second) + " left";
                }
                set_text(line2_, l2, kTextGrey);
            } else {
                set_text(line1_, "Checking the card and the drive...", kTextGrey);
                set_text(line2_, "", kTextGrey);
            }
            hints = confirm_stop_ ? "#FF504A Stop the copy?#  #31CE31 Enter# stop   #31CE31 ESC# keep copying"
                                  : "Don't remove the card or drive.   #31CE31 ESC# stop";
            break;
        }
        case Stage::Finished: {
            const auto& r = s.result;
            lv_obj_remove_flag(bar_, LV_OBJ_FLAG_HIDDEN);
            const bool good = r.status == model::JobStatus::Ok;
            lv_bar_set_value(bar_, good ? 1000 : lv_bar_get_value(bar_), LV_ANIM_OFF);
            lv_obj_set_style_bg_color(bar_, lv_color_hex(good ? kKeyGreen : kErrorRed), LV_PART_INDICATOR);
            std::string head;
            uint32_t color = kKeyGreen;
            switch (r.status) {
                case model::JobStatus::Ok: head = "Done. Safe to remove the card."; break;
                case model::JobStatus::Errors: head = std::to_string(r.failed) + " file(s) NOT copied. Keep the card."; color = kErrorRed; break;
                case model::JobStatus::Failed: head = "Stopped: " + r.error; color = kErrorRed; break;
                case model::JobStatus::Cancelled: head = "Stopped. Re-run to finish."; color = kHiddenOrange; break;
            }
            set_text(state_, model::status_name(r.status), color);
            set_text(line1_, head, color);
            std::string l2 = std::to_string(r.copied) + " copied (" + gb(r.bytes_copied) + "), " +
                             std::to_string(r.skipped) + " skipped";
            if (r.failed) l2 += ", " + std::to_string(r.failed) + " failed";
            if (r.copied && r.seconds > 0) l2 += ", " + duration(r.seconds) + ", " + rate(static_cast<double>(r.bytes_copied) / r.seconds);
            if (r.status == model::JobStatus::Errors && !r.error.empty()) l2 = r.error;
            set_text(line2_, l2, kTextGrey);
            hints = "#31CE31 Enter# check again   #31CE31 E# eject   hold #31CE31 ESC# quit";
            break;
        }
        case Stage::Problem:
            set_text(state_, "problem", kErrorRed);
            lv_obj_add_flag(bar_, LV_OBJ_FLAG_HIDDEN);
            set_text(line1_, "Can't copy:", kErrorRed);
            set_text(line2_, s.message, kTextWhite);
            lv_label_set_long_mode(line2_, LV_LABEL_LONG_SCROLL_CIRCULAR);
            break;
    }
    if (s.stage != Stage::Problem) lv_label_set_long_mode(line2_, LV_LABEL_LONG_DOT);
    if (s.stage != Stage::Copying) confirm_stop_ = false;
    if (lv_tick_get() >= toast_until_) set_text(footer_, s.simulated ? std::string("[sim] ") + hints : hints, kTextGrey);
}

bool HomeScreen::key_listener(uint32_t key, const char*, bool long_pressed, void* user_data) {
    auto* self = static_cast<HomeScreen*>(user_data);
    return self && self->handle_key(key, long_pressed);
}

bool HomeScreen::handle_key(uint32_t key, bool long_pressed) {
    if (long_pressed) {
        if (key == LV_KEY_ESC) {
            // Quitting mid-copy: stop it cleanly first (the .part is deleted); main() waits for the worker.
            controller_.request_cancel();
            quit_requested_ = true;
        }
        return true;
    }
    const Snapshot s = controller_.snapshot();
    if (s.stage == Stage::Copying) {
        if (key == LV_KEY_ESC) {
            confirm_stop_ = !confirm_stop_;
        } else if (key == LV_KEY_ENTER && confirm_stop_) {
            controller_.request_cancel();
            confirm_stop_ = false;
        }
        refresh();
        return true;
    }
    if (controller_.busy()) return true;
    switch (key) {
        case LV_KEY_ENTER:
            if (s.stage == Stage::Ready && !s.plan.todo.empty()) controller_.start_copy();
            else if (s.stage != Stage::Ready) controller_.rescan();
            break;
        case 'r':
        case 'R':
            controller_.rescan();
            break;
        case 'e':
        case 'E':
            controller_.eject();
            break;
        case LV_KEY_ESC:
            toast("Hold ESC to exit");
            break;
        default:
            break;
    }
    refresh();
    return true;
}

} // namespace view
