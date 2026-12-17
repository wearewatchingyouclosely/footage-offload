/*
 * SPDX-License-Identifier: MIT
 *
 * Small filesystem helpers for the offload engine. No LVGL, no globals.
 */

#pragma once

#include <cstdint>
#include <string>

namespace model {

// path itself if nothing is there, else "name (2).ext", "name (3).ext"... (a dangling symlink counts as taken)
std::string free_name(const std::string& path);

bool path_exists(const std::string& path);  // lstat succeeds

// True if path is the root of a mounted filesystem: its device differs from its parent's, or it is "/".
bool is_mount_point(const std::string& path);

// True if path lives on the same filesystem as "/" (on the device: its own SD card).
bool on_root_filesystem(const std::string& path);

// Bytes an unprivileged user can still write at path, or -1 on error.
int64_t free_bytes(const std::string& path);

// True if path is on a FAT12/16/32 filesystem (4 GiB - 1 file size limit).
bool on_fat_filesystem(const std::string& path);

// "1.4 GB" style, powers of 1000 to match what drives and cameras print on the label.
std::string human_bytes(uint64_t bytes);

// Local calendar day of a Unix time: "2026-11-14".
std::string local_day(int64_t unix_time);

// Shell-style match of one name against a pattern (fnmatch, case-sensitive).
bool name_matches(const std::string& name, const std::string& pattern);

// fsync a directory so a rename or create inside it is on disk. Returns false on error (errno kept).
bool sync_directory(const std::string& dir);

} // namespace model
