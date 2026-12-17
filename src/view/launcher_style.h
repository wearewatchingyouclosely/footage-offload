/*
 * SPDX-License-Identifier: MIT
 *
 * The stock launcher's look, measured from its own screens (learn/04_APP_DEV_GUIDE), so All Apps and
 * its dialogs don't stand out from the rest of the device.
 */

#pragma once

#include <cstdint>

namespace view {

constexpr uint32_t kBlack = 0x000000;
constexpr uint32_t kTitleYellow = 0xCDAA00;
constexpr uint32_t kSelectGrey = 0x292829;
constexpr uint32_t kTextWhite = 0xFFFFFF;
constexpr uint32_t kTextGrey = 0x9C9D9C;
constexpr uint32_t kHiddenOrange = 0xF6A131;
constexpr uint32_t kKeyGreen = 0x31CE31;
constexpr uint32_t kErrorRed = 0xFF504A;
constexpr uint32_t kPanelGrey = 0x202020;
constexpr uint32_t kBorderGrey = 0x414441;

constexpr int32_t kWidth = 320;
constexpr int32_t kHeight = 170;

} // namespace view
