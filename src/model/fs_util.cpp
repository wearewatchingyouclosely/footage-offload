/*
 * SPDX-License-Identifier: MIT
 */

#include "fs_util.h"

#include <cerrno>
#include <cstdio>
#include <ctime>

#include <fcntl.h>
#include <fnmatch.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/statvfs.h>
#include <unistd.h>

namespace model {

bool path_exists(const std::string& path) {
    struct stat st{};
    return ::lstat(path.c_str(), &st) == 0;
}

std::string free_name(const std::string& path) {
    if (!path_exists(path)) return path;
    const auto slash = path.find_last_of('/');
    const auto dot = path.find_last_of('.');
    const bool has_ext = dot != std::string::npos && (slash == std::string::npos || dot > slash + 1);
    const std::string stem = has_ext ? path.substr(0, dot) : path;
    const std::string ext = has_ext ? path.substr(dot) : std::string();
    for (int n = 2;; ++n) {
        std::string candidate = stem + " (" + std::to_string(n) + ")" + ext;
        if (!path_exists(candidate)) return candidate;
    }
}

bool is_mount_point(const std::string& path) {
    struct stat self{}, parent{};
    if (::stat(path.c_str(), &self) != 0 || !S_ISDIR(self.st_mode)) return false;
    const std::string up = path + "/..";
    if (::stat(up.c_str(), &parent) != 0) return false;
    if (self.st_dev != parent.st_dev) return true;
    return self.st_ino == parent.st_ino;  // "/" is its own parent
}

bool on_root_filesystem(const std::string& path) {
    struct stat self{}, root{};
    if (::stat(path.c_str(), &self) != 0 || ::stat("/", &root) != 0) return false;
    return self.st_dev == root.st_dev;
}

int64_t free_bytes(const std::string& path) {
    struct statvfs fs{};
    if (::statvfs(path.c_str(), &fs) != 0) return -1;
    return static_cast<int64_t>(fs.f_bavail) * static_cast<int64_t>(fs.f_frsize);
}

bool on_fat_filesystem(const std::string& path) {
    struct statfs fs{};
    if (::statfs(path.c_str(), &fs) != 0) return false;
    return fs.f_type == 0x4d44;  // MSDOS_SUPER_MAGIC (vfat); exFAT has its own magic
}

std::string human_bytes(uint64_t bytes) {
    static const char* units[] = {"B", "KB", "MB", "GB", "TB"};
    double value = static_cast<double>(bytes);
    int unit = 0;
    while (value >= 1000.0 && unit < 4) {
        value /= 1000.0;
        ++unit;
    }
    char text[32];
    if (unit == 0) std::snprintf(text, sizeof(text), "%llu B", static_cast<unsigned long long>(bytes));
    else std::snprintf(text, sizeof(text), value < 10 ? "%.2f %s" : value < 100 ? "%.1f %s" : "%.0f %s", value,
                       units[unit]);
    return text;
}

std::string local_day(int64_t unix_time) {
    const time_t t = static_cast<time_t>(unix_time);
    struct tm tm{};
    localtime_r(&t, &tm);
    char text[16];
    std::strftime(text, sizeof(text), "%Y-%m-%d", &tm);
    return text;
}

bool name_matches(const std::string& name, const std::string& pattern) {
    return ::fnmatch(pattern.c_str(), name.c_str(), FNM_PERIOD) == 0;
}

bool sync_directory(const std::string& dir) {
    const int fd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return false;
    const bool ok = ::fsync(fd) == 0 || errno == EINVAL;  // some filesystems can't fsync a directory
    const int saved = errno;
    ::close(fd);
    errno = saved;
    return ok;
}

} // namespace model
