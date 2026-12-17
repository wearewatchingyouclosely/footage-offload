/*
 * SPDX-License-Identifier: MIT
 */

#include "manifest.h"

#include "nlohmann/json.hpp"

#include <cerrno>
#include <cstring>
#include <fstream>

#include <fcntl.h>
#include <unistd.h>

namespace model {

std::string Manifest::key(const std::string& card, const std::string& rel, uint64_t size, int64_t mtime) {
    std::string k = card;
    k.push_back('\0');
    k += rel;
    k.push_back('\0');
    k += std::to_string(size);
    k.push_back('\0');
    k += std::to_string(mtime);
    return k;
}

bool Manifest::load(const std::string& path, std::string* error) {
    path_ = path;
    index_.clear();
    bad_lines_ = 0;
    std::ifstream in(path);
    if (!in) {
        if (errno == ENOENT) return true;
        if (error) *error = "cannot read the manifest " + path + ": " + std::strerror(errno);
        return false;
    }
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        auto j = nlohmann::json::parse(line, nullptr, false);
        if (j.is_discarded() || !j.is_object() || !j.contains("card") || !j.contains("rel") ||
            !j.contains("size") || !j.contains("mtime") || !j.contains("dest")) {
            ++bad_lines_;  // e.g. the last line, cut short by a power loss
            continue;
        }
        ManifestRecord r;
        r.card = j.value("card", "");
        r.rel = j.value("rel", "");
        r.size = j.value("size", uint64_t{0});
        r.mtime = j.value("mtime", int64_t{0});
        r.dest = j.value("dest", "");
        r.sha256 = j.value("sha256", "");
        r.job = j.value("job", "");
        index_[key(r.card, r.rel, r.size, r.mtime)] = r;
    }
    if (in.bad()) {
        if (error) *error = "error reading the manifest " + path;
        return false;
    }
    return true;
}

const ManifestRecord* Manifest::find(const std::string& card, const std::string& rel, uint64_t size,
                                     int64_t mtime) const {
    const auto it = index_.find(key(card, rel, size, mtime));
    return it == index_.end() ? nullptr : &it->second;
}

bool Manifest::append(const ManifestRecord& r, std::string* error) {
    nlohmann::json j = {{"card", r.card}, {"rel", r.rel},       {"size", r.size}, {"mtime", r.mtime},
                        {"dest", r.dest}, {"sha256", r.sha256}, {"job", r.job}};
    std::string line = j.dump() + "\n";
    const int fd = ::open(path_.c_str(), O_RDWR | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) {
        if (error) *error = "cannot write the manifest: " + std::string(std::strerror(errno));
        return false;
    }
    // A torn line from an earlier crash has no newline; start on a fresh line so this record stays whole.
    const off_t end = ::lseek(fd, 0, SEEK_END);
    char last = '\n';
    if (end > 0 && ::pread(fd, &last, 1, end - 1) == 1 && last != '\n') line.insert(line.begin(), '\n');
    size_t done = 0;
    while (done < line.size()) {
        const ssize_t n = ::write(fd, line.data() + done, line.size() - done);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (error) *error = "cannot write the manifest: " + std::string(std::strerror(errno));
            ::close(fd);
            return false;
        }
        done += static_cast<size_t>(n);
    }
    if (::fsync(fd) != 0) {
        if (error) *error = "cannot flush the manifest: " + std::string(std::strerror(errno));
        ::close(fd);
        return false;
    }
    ::close(fd);
    index_[key(r.card, r.rel, r.size, r.mtime)] = r;
    return true;
}

} // namespace model
