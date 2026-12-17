/*
 * SPDX-License-Identifier: MIT
 *
 * What has been backed up, kept on the backup drive itself (<drive>/.footage-offload/manifest.jsonl) so the
 * record travels with the drive. One JSON object per line, appended and fsynced after each verified file. A
 * line cut short by a power loss is ignored when loading, so the file never needs rewriting.
 */

#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>

namespace model {

struct ManifestRecord {
    std::string card;   // card id (filesystem UUID)
    std::string rel;    // path on the card, relative to the card root
    uint64_t size = 0;
    int64_t mtime = 0;  // whole seconds
    std::string dest;   // where the copy is, relative to the drive root
    std::string sha256; // of the card file; empty when only the size was checked
    std::string job;    // job id that wrote it
};

class Manifest {
public:
    // Loads path if it exists. Returns false only on a read error (a missing file is an empty manifest).
    bool load(const std::string& path, std::string* error);
    const ManifestRecord* find(const std::string& card, const std::string& rel, uint64_t size,
                               int64_t mtime) const;
    // Appends one line and fsyncs it. The record is also added to the in-memory index.
    bool append(const ManifestRecord& record, std::string* error);
    size_t size() const { return index_.size(); }
    size_t bad_lines() const { return bad_lines_; }

private:
    static std::string key(const std::string& card, const std::string& rel, uint64_t size, int64_t mtime);
    std::string path_;
    std::unordered_map<std::string, ManifestRecord> index_;
    size_t bad_lines_ = 0;
};

} // namespace model
