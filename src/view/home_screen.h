/*
 * SPDX-License-Identifier: MIT
 *
 * The one screen of phase 1: card, drive, what a copy would do, then progress and the result. Keyboard only,
 * 320x170, styled like the stock launcher (black, yellow title, grey key-hint footer).
 *
 * Keys: Enter = copy (or rescan after a job), R = rescan, E = eject, ESC = stop a running copy (asks first),
 * hold ESC = quit (a running copy is stopped cleanly first).
 */

#pragma once

#include "lvgl.h"
#include "offload_controller.h"

namespace view {

class HomeScreen {
public:
    HomeScreen() = default;
    ~HomeScreen();
    HomeScreen(const HomeScreen&) = delete;
    HomeScreen& operator=(const HomeScreen&) = delete;

    void build();
    bool quit_requested() const { return quit_requested_; }
    OffloadController& controller() { return controller_; }

private:
    static bool key_listener(uint32_t key, const char* name, bool long_pressed, void* user_data);
    static void on_timer(lv_timer_t* timer);
    bool handle_key(uint32_t key, bool long_pressed);
    void refresh();
    void toast(const char* text);

    OffloadController controller_;
    bool quit_requested_ = false;
    bool confirm_stop_ = false;
    uint32_t toast_until_ = 0;
    uint32_t last_poll_ = 0;

    lv_obj_t* screen_ = nullptr;
    lv_obj_t* state_ = nullptr;
    lv_obj_t* card_name_ = nullptr;
    lv_obj_t* card_info_ = nullptr;
    lv_obj_t* drive_name_ = nullptr;
    lv_obj_t* drive_info_ = nullptr;
    lv_obj_t* bar_ = nullptr;
    lv_obj_t* line1_ = nullptr;
    lv_obj_t* line2_ = nullptr;
    lv_obj_t* footer_ = nullptr;
    lv_timer_t* timer_ = nullptr;
};

} // namespace view
