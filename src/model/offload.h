/*
 * SPDX-License-Identifier: MIT
 *
 * The offload engine: copies a mounted camera card to a mounted backup drive, sorted into day folders, and
 * proves each copy before it gets its final name. No LVGL, no mounting: the caller hands it two folders.
 *
 * Rules (each one has a test in tests/test_offload.cpp):
 *  1. The card is only ever opened read-only. Nothing on it is created, changed, renamed or deleted.
 *  2. A copy is written as "<name>.part", fsynced, checked (size, and SHA-256 re-read from the drive when
 *     verify is Sha256), given the card file's mtime, then renamed. A file under its final name is complete.
 *  3. A card file already in the manifest (same card id, path, size, mtime) with its copy still whole is
 *     skipped. A matching file already at the target (same size and mtime) is adopted without copying.
 *  4. An existing different file is never overwritten: the new copy gets "name (2).ext". The final rename
 *     uses RENAME_NOREPLACE, so even a file that appears mid-copy is not replaced.
 *  5. Truncation heals: a copy whose size comes out wrong is deleted and copied again (once); a leftover
 *     .part is removed; a recorded copy that is now shorter than the card file is replaced.
 *  6. The job refuses to start, before writing anything, if the drive is not a mount point (or is on the
 *     device's own SD card) or lacks space for the new files plus a reserve.
 *  7. Card pulled, read error, drive write error or cancel: the job stops, deletes the .part it was writing,
 *     and a re-run carries on where it stopped.
 */

#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace model {

enum class VerifyMode { Size, Sha256 };

std::vector<std::string> default_excludes();

struct OffloadOptions {
    std::string source_root;  // the mounted card (read-only mount expected)
    std::string card_id;      // filesystem UUID of the card
    std::string card_label;   // filesystem label, may be empty
    std::string dest_root;    // the mounted backup drive
    // Folder template under dest_root. {day} = local day the file was shot (from its mtime), {date} = today,
    // {label} = card label, {card} = card id. With {day} the card's own folders are dropped: every file goes
    // straight into its day folder.
    std::string folder_template = "Footage/{day}";
    VerifyMode verify = VerifyMode::Sha256;
    bool only_dcim = true;         // copy DCIM/ when the card has one, else the whole card
    bool exclude_proxies = true;   // skip GoPro .LRV (low-res proxy) and .THM (thumbnail)
    std::vector<std::string> exclude = default_excludes();
    bool require_mount_point = true;   // tests turn this off to use a plain folder as the "drive"
    uint64_t reserve_bytes = 64ull << 20;  // free space to leave on the drive
    size_t chunk_bytes = 2u << 20;     // read/write chunk
    int chunks_in_flight = 4;          // reader runs ahead of the writer by this many chunks

    // Test hooks. fault_read: called before each read; return an errno to make that read fail.
    std::function<int(const std::string& rel, uint64_t offset)> fault_read;
    // after_write: called once the .part is fully written and fsynced, before it is checked. Tests use it to
    // truncate or corrupt the .part, or to look at the folder mid-copy.
    std::function<void(const std::string& rel, const std::string& part_path, int attempt)> after_write;
};

struct SourceFile {
    std::string rel;
    uint64_t size = 0;
    int64_t mtime = 0;
};

struct PlannedFile {
    SourceFile file;
    std::string target;   // absolute path it would be copied to, before name-collision handling
    std::string heal;     // non-empty: a recorded copy at this path is truncated and will be replaced
};

struct OffloadPlan {
    bool ok = false;
    std::string error;           // why the job would refuse, if !ok
    std::string source_dir;      // the folder actually scanned (card root or its DCIM/)
    std::vector<SourceFile> all; // every file that counts, after exclusions
    std::vector<PlannedFile> todo;
    std::vector<PlannedFile> adopt;  // already at the target, only needs a manifest record
    size_t known = 0;            // already in the manifest and whole on the drive
    uint64_t todo_bytes = 0;
    uint64_t all_bytes = 0;
    int64_t free_bytes = -1;
    size_t manifest_bad_lines = 0;
};

enum class Phase { Idle, Scanning, Copying, Verifying, Finishing, Done };

struct OffloadProgress {
    Phase phase = Phase::Idle;
    size_t file_index = 0;     // 1-based index of the file being worked on
    size_t files_total = 0;    // files to copy in this job
    uint64_t bytes_done = 0;   // bytes copied so far (copy pass only)
    uint64_t bytes_total = 0;
    uint64_t file_done = 0;    // bytes of the current file through the current pass
    uint64_t file_size = 0;
    std::string current;       // card path of the current file
    double bytes_per_second = 0;  // copied bytes over wall time, verify included
};

enum class JobStatus { Ok, Errors, Failed, Cancelled };
const char* status_name(JobStatus status);

struct OffloadResult {
    JobStatus status = JobStatus::Failed;
    std::string job_id;
    std::string error;         // why the job stopped (Failed/Cancelled), or the first file error (Errors)
    size_t files_total = 0;    // files on the card that count
    size_t copied = 0;
    size_t skipped = 0;        // known + adopted
    size_t failed = 0;
    size_t healed = 0;         // truncated copies replaced
    size_t retried = 0;        // copies that failed a check once and were redone
    size_t stale_parts_removed = 0;
    uint64_t bytes_copied = 0;
    double seconds = 0;
    std::string dest_folder;   // e.g. "Footage" (the folder holding the day folders)
};

using ProgressFn = std::function<void(const OffloadProgress&)>;

class Offloader {
public:
    explicit Offloader(OffloadOptions options);
    // What a job would do. Reads the card and the drive; writes nothing.
    OffloadPlan plan() const;
    // Runs the job. progress is called from this thread, at most a few times a second. cancel may be null.
    OffloadResult run(const ProgressFn& progress, const std::atomic<bool>* cancel);

    static constexpr const char* kStateDir = ".footage-offload";

private:
    struct Abort {
        std::string message;
    };
    OffloadPlan plan_internal(bool for_run) const;
    std::string target_for(const SourceFile& file) const;
    std::string template_base() const;
    bool copy_file(const PlannedFile& item, const std::string& target, std::string* sha_out, std::string* why,
                   int attempt, const ProgressFn& progress, OffloadProgress& state,
                   const std::atomic<bool>* cancel);

    OffloadOptions opt_;
    std::string today_;
};

} // namespace model
