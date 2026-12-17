/*
 * SPDX-License-Identifier: MIT
 *
 * Small SHA-256 (FIPS 180-4) with no dependencies, so the model library builds the same on the PC and in the
 * CM0 sysroot. About 60 MB/s on one A53 core, which is faster than the USB link it checks.
 */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace model {

class Sha256 {
public:
    Sha256() { reset(); }
    void reset();
    void update(const void* data, size_t size);
    std::array<uint8_t, 32> finish();
    std::string finish_hex();

private:
    void block(const uint8_t* p);
    uint32_t h_[8];
    uint8_t buf_[64];
    size_t buf_len_ = 0;
    uint64_t total_ = 0;
};

} // namespace model
