/*
 * SPDX-License-Identifier: MIT
 */

#include "offload.h"

#include "fs_util.h"
#include "manifest.h"
#include "sha256.h"

#include "nlohmann/json.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <filesystem>
#include <mutex>
#include <thread>

#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace model {
namespace fs = std::filesystem;

namespace {

using Clock = std::chrono::steady_clock;

struct Cancelled {};

std::string errno_text(int err) { return std::strerror(err); }

std::string join(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    return a.back() == '/' ? a + b : a + "/" + b;
}

std::string basename_of(const std::string& rel) {
    const auto slash = rel.find_last_of('/');
    return slash == std::string::npos ? rel : rel.substr(slash + 1);
}

std::string dirname_of(const std::string& path) {
    const auto slash = path.find_last_of('/');
    return slash == std::string::npos ? std::string(".") : path.substr(0, slash);
}

bool ends_with(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
    return s;
}

// A label is user text: keep it to a safe single path component.
std::string safe_component(const std::string& text) {
    std::string out;
    for (const unsigned char c : text) out.push_back(std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == ' ' ? c : '_');
    while (!out.empty() && (out.back() == ' ' || out.back() == '.')) out.pop_back();
    while (!out.empty() && (out.front() == ' ' || out.front() == '.')) out.erase(out.begin());
    return out.substr(0, 60);
}

std::string replace_all(std::string s, const std::string& from, const std::string& to) {
    for (size_t pos = 0; (pos = s.find(from, pos)) != std::string::npos; pos += to.size()) s.replace(pos, from.size(), to);
    return s;
}

std::string job_stamp(std::time_t t) {
    struct tm tm{};
    localtime_r(&t, &tm);
    char text[32];
    std::strftime(text, sizeof(text), "%Y%m%d-%H%M%S", &tm);
    return text;
}

bool excluded(const std::string& name, const OffloadOptions& opt) {
    for (const auto& pattern : opt.exclude)
        if (name_matches(name, pattern)) return true;
    if (opt.exclude_proxies) {
        const std::string l = lower(name);
        if (ends_with(l, ".lrv") || ends_with(l, ".thm")) return true;
    }
    return false;
}

// Every regular file under dir (sorted), relative to root. Symlinks are skipped. Any read error stops the scan:
// a card that can't be listed fully must not be reported as "everything copied".
void scan_dir(const std::string& root, const std::string& rel_dir, const OffloadOptions& opt,
              std::vector<SourceFile>& out) {
    const std::string dir = join(root, rel_dir);
    DIR* d = ::opendir(dir.c_str());
    if (!d) throw std::runtime_error("cannot read the card folder " + (rel_dir.empty() ? "/" : rel_dir) + ": " +
                                     errno_text(errno));
    std::vector<std::string> names;
    errno = 0;
    while (struct dirent* e = ::readdir(d)) {
        const std::string name = e->d_name;
        if (name != "." && name != "..") names.push_back(name);
        errno = 0;
    }
    const int err = errno;
    ::closedir(d);
    if (err) throw std::runtime_error("cannot read the card folder " + rel_dir + ": " + errno_text(err));
    std::sort(names.begin(), names.end());
    for (const auto& name : names) {
        if (excluded(name, opt)) continue;
        const std::string rel = rel_dir.empty() ? name : rel_dir + "/" + name;
        struct stat st{};
        if (::lstat(join(root, rel).c_str(), &st) != 0)
            throw std::runtime_error("cannot read " + rel + " on the card: " + errno_text(errno));
        if (S_ISDIR(st.st_mode)) scan_dir(root, rel, opt, out);
        else if (S_ISREG(st.st_mode)) out.push_back({rel, static_cast<uint64_t>(st.st_size), static_cast<int64_t>(st.st_mtim.tv_sec)});
    }
}

// The bounded hand-off between the card reader thread and the drive writer.
struct Pipe {
    std::mutex m;
    std::condition_variable cv;
    std::deque<size_t> free_slots, full_slots;
    std::vector<std::vector<char>> data;
    std::vector<size_t> len;
    bool reader_done = false;
    bool stop = false;
    int read_error = 0;
    uint64_t read_total = 0;
};

ssize_t write_all(int fd, const char* p, size_t n) {
    size_t done = 0;
    while (done < n) {
        const ssize_t w = ::write(fd, p + done, n - done);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (w == 0) {
            errno = EIO;
            return -1;
        }
        done += static_cast<size_t>(w);
    }
    return static_cast<ssize_t>(done);
}

} // namespace

std::vector<std::string> default_excludes() {
    return {"System Volume Information", "$RECYCLE.BIN", ".Trashes", ".Spotlight-V100", ".fseventsd",
            ".TemporaryItems", "._*", ".DS_Store", "Thumbs.db", "*.part"};
}

const char* status_name(JobStatus status) {
    switch (status) {
        case JobStatus::Ok: return "ok";
        case JobStatus::Errors: return "errors";
        case JobStatus::Failed: return "failed";
        case JobStatus::Cancelled: return "cancelled";
    }
    return "?";
}

Offloader::Offloader(OffloadOptions options) : opt_(std::move(options)) {
    today_ = local_day(static_cast<int64_t>(std::time(nullptr)));
    if (opt_.chunk_bytes < 4096) opt_.chunk_bytes = 4096;
    if (opt_.chunks_in_flight < 2) opt_.chunks_in_flight = 2;
}

std::string Offloader::template_base() const {
    std::string base;
    size_t start = 0;
    const std::string& t = opt_.folder_template;
    while (start <= t.size()) {
        const auto slash = t.find('/', start);
        const std::string part = t.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
        if (part.find('{') != std::string::npos || part.empty()) break;
        base = base.empty() ? part : base + "/" + part;
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    return base;
}

std::string Offloader::target_for(const SourceFile& file) const {
    std::string folder = opt_.folder_template;
    folder = replace_all(folder, "{day}", local_day(file.mtime));
    folder = replace_all(folder, "{date}", today_);
    folder = replace_all(folder, "{label}", safe_component(opt_.card_label).empty() ? "card" : safe_component(opt_.card_label));
    folder = replace_all(folder, "{card}", safe_component(opt_.card_id).empty() ? "unknown" : safe_component(opt_.card_id));
    const bool by_day = opt_.folder_template.find("{day}") != std::string::npos;
    const std::string inner = by_day ? basename_of(file.rel) : file.rel;
    return join(join(opt_.dest_root, folder), inner);
}

OffloadPlan Offloader::plan() const { return plan_internal(false); }

OffloadPlan Offloader::plan_internal(bool) const {
    OffloadPlan plan;
    struct stat st{};
    if (::stat(opt_.source_root.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
        plan.error = "the card is not readable (" + opt_.source_root + ")";
        return plan;
    }
    if (::stat(opt_.dest_root.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
        plan.error = "the backup drive is not there (" + opt_.dest_root + ")";
        return plan;
    }
    if (opt_.require_mount_point) {
        // Without these checks a missing drive would quietly fill the device's own SD card.
        if (!is_mount_point(opt_.dest_root)) {
            plan.error = "no drive is mounted at " + opt_.dest_root;
            return plan;
        }
        if (on_root_filesystem(opt_.dest_root)) {
            plan.error = opt_.dest_root + " is on the device's own SD card, not a backup drive";
            return plan;
        }
    }
    if (opt_.card_id.empty()) {
        plan.error = "the card has no id";
        return plan;
    }
    // The template must stay inside the drive.
    {
        const fs::path probe = fs::path(opt_.folder_template).lexically_normal();
        bool bad = opt_.folder_template.empty() || probe.is_absolute();
        for (const auto& part : probe) bad = bad || part == "..";
        if (bad) {
            plan.error = "folder template is not valid: " + opt_.folder_template;
            return plan;
        }
    }

    std::string scan_rel;
    if (opt_.only_dcim && ::stat(join(opt_.source_root, "DCIM").c_str(), &st) == 0 && S_ISDIR(st.st_mode)) scan_rel = "DCIM";
    plan.source_dir = join(opt_.source_root, scan_rel);
    try {
        scan_dir(opt_.source_root, scan_rel, opt_, plan.all);
    } catch (const std::exception& e) {
        plan.error = e.what();
        return plan;
    }

    Manifest manifest;
    std::string error;
    if (!manifest.load(join(join(opt_.dest_root, kStateDir), "manifest.jsonl"), &error)) {
        plan.error = error;
        return plan;
    }
    plan.manifest_bad_lines = manifest.bad_lines();

    for (const auto& file : plan.all) {
        plan.all_bytes += file.size;
        if (const auto* rec = manifest.find(opt_.card_id, file.rel, file.size, file.mtime)) {
            const std::string copy = join(opt_.dest_root, rec->dest);
            struct stat cs{};
            if (::lstat(copy.c_str(), &cs) == 0 && S_ISREG(cs.st_mode)) {
                if (static_cast<uint64_t>(cs.st_size) == file.size) {
                    ++plan.known;
                    continue;
                }
                if (static_cast<uint64_t>(cs.st_size) < file.size) {
                    // Our own recorded copy came out short (power loss before the drive flushed, a bad
                    // drive...): replace it.
                    plan.todo.push_back({file, copy, copy});
                    plan.todo_bytes += file.size;
                    continue;
                }
            }
            // Recorded copy gone or now bigger (someone else's file): copy again under a free name.
        }
        const std::string target = target_for(file);
        struct stat ts{};
        if (::lstat(target.c_str(), &ts) == 0 && S_ISREG(ts.st_mode) && static_cast<uint64_t>(ts.st_size) == file.size &&
            static_cast<int64_t>(ts.st_mtim.tv_sec) == file.mtime) {
            plan.adopt.push_back({file, target, ""});
            continue;
        }
        plan.todo.push_back({file, target, ""});
        plan.todo_bytes += file.size;
    }

    plan.free_bytes = free_bytes(opt_.dest_root);
    if (!plan.todo.empty()) {
        if (plan.free_bytes < 0 || static_cast<uint64_t>(plan.free_bytes) < plan.todo_bytes + opt_.reserve_bytes) {
            plan.error = "not enough space on the backup drive: need " + human_bytes(plan.todo_bytes + opt_.reserve_bytes) +
                         ", " + human_bytes(plan.free_bytes < 0 ? 0 : static_cast<uint64_t>(plan.free_bytes)) + " free";
            return plan;
        }
        if (on_fat_filesystem(opt_.dest_root)) {
            for (const auto& item : plan.todo) {
                if (item.file.size > 0xFFFFFFFFull) {
                    plan.error = item.file.rel + " is over 4 GB, which a FAT32 drive can't hold; use exFAT or ext4";
                    return plan;
                }
            }
        }
    }
    plan.ok = true;
    return plan;
}

bool Offloader::copy_file(const PlannedFile& item, const std::string& target, std::string* sha_out, std::string* why,
                          int attempt, const ProgressFn& progress, OffloadProgress& state,
                          const std::atomic<bool>* cancel) {
    const SourceFile& file = item.file;
    const std::string part = target + ".part";
    if (::unlink(part.c_str()) != 0 && errno != ENOENT)
        throw Abort{"cannot remove an old " + basename_of(part) + " on the backup drive: " + errno_text(errno)};

    const std::string src_path = join(opt_.source_root, file.rel);
    int src = ::open(src_path.c_str(), O_RDONLY | O_CLOEXEC | O_NOATIME);
    if (src < 0 && errno == EPERM) src = ::open(src_path.c_str(), O_RDONLY | O_CLOEXEC);
    if (src < 0) throw Abort{"the card stopped responding: cannot open " + file.rel + ": " + errno_text(errno)};
    struct stat ss{};
    if (::fstat(src, &ss) != 0 || static_cast<uint64_t>(ss.st_size) != file.size) {
        ::close(src);
        *why = file.rel + " changed size on the card since the scan";
        return false;
    }
    ::posix_fadvise(src, 0, 0, POSIX_FADV_SEQUENTIAL);

    const int out = ::open(part.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (out < 0) {
        const int err = errno;
        ::close(src);
        throw Abort{err == ENOSPC ? "the backup drive is full" : "cannot write to the backup drive: " + errno_text(err)};
    }

    Pipe pipe;
    pipe.data.assign(static_cast<size_t>(opt_.chunks_in_flight), std::vector<char>(opt_.chunk_bytes));
    pipe.len.assign(pipe.data.size(), 0);
    for (size_t i = 0; i < pipe.data.size(); ++i) pipe.free_slots.push_back(i);
    Sha256 source_hash;

    std::thread reader([&] {
        uint64_t offset = 0;
        for (;;) {
            size_t slot;
            {
                std::unique_lock<std::mutex> lock(pipe.m);
                pipe.cv.wait(lock, [&] { return pipe.stop || !pipe.free_slots.empty(); });
                if (pipe.stop) break;
                slot = pipe.free_slots.front();
                pipe.free_slots.pop_front();
            }
            auto& buf = pipe.data[slot];
            size_t got = 0;
            int err = 0;
            while (got < buf.size()) {
                if (opt_.fault_read) {
                    err = opt_.fault_read(file.rel, offset + got);
                    if (err) break;
                }
                const ssize_t n = ::read(src, buf.data() + got, buf.size() - got);
                if (n < 0) {
                    if (errno == EINTR) continue;
                    err = errno;
                    break;
                }
                if (n == 0) break;
                got += static_cast<size_t>(n);
            }
            if (got) {
                source_hash.update(buf.data(), got);
                ::posix_fadvise(src, static_cast<off_t>(offset), static_cast<off_t>(got), POSIX_FADV_DONTNEED);
            }
            offset += got;
            std::lock_guard<std::mutex> lock(pipe.m);
            pipe.read_total = offset;
            if (err) {
                pipe.read_error = err;
                pipe.free_slots.push_back(slot);
                pipe.reader_done = true;
                pipe.cv.notify_all();
                break;
            }
            if (got) {
                pipe.len[slot] = got;
                pipe.full_slots.push_back(slot);
            } else {
                pipe.free_slots.push_back(slot);
            }
            if (got < buf.size()) {  // end of file
                pipe.reader_done = true;
                pipe.cv.notify_all();
                break;
            }
            pipe.cv.notify_all();
        }
    });

    // Writer: keep at most ~two 16 MiB windows of dirty pages, so a 4 GB file doesn't fill the page cache.
    constexpr uint64_t kWindow = 16ull << 20;
    uint64_t written = 0, window_start = 0, prev_window = 0;
    bool have_prev = false;
    int write_error = 0;
    bool cancelled = false;
    auto last_report = Clock::now();
    for (;;) {
        size_t slot;
        {
            std::unique_lock<std::mutex> lock(pipe.m);
            pipe.cv.wait(lock, [&] { return !pipe.full_slots.empty() || pipe.reader_done; });
            if (pipe.full_slots.empty()) break;  // reader finished and everything is written
            slot = pipe.full_slots.front();
            pipe.full_slots.pop_front();
        }
        const size_t n = pipe.len[slot];
        if (write_all(out, pipe.data[slot].data(), n) < 0) write_error = errno;
        {
            std::lock_guard<std::mutex> lock(pipe.m);
            pipe.free_slots.push_back(slot);
            if (write_error) pipe.stop = true;
            pipe.cv.notify_all();
        }
        if (write_error) break;
        written += n;
        state.bytes_done += n;
        state.file_done = written;
        if (written - window_start >= kWindow) {
            ::sync_file_range(out, static_cast<off_t>(window_start), static_cast<off_t>(written - window_start),
                              SYNC_FILE_RANGE_WRITE);
            if (have_prev) {
                ::sync_file_range(out, static_cast<off_t>(prev_window), static_cast<off_t>(window_start - prev_window),
                                  SYNC_FILE_RANGE_WAIT_BEFORE | SYNC_FILE_RANGE_WRITE | SYNC_FILE_RANGE_WAIT_AFTER);
                ::posix_fadvise(out, static_cast<off_t>(prev_window), static_cast<off_t>(window_start - prev_window),
                                POSIX_FADV_DONTNEED);
            }
            prev_window = window_start;
            have_prev = true;
            window_start = written;
        }
        if (cancel && cancel->load()) {
            cancelled = true;
            std::lock_guard<std::mutex> lock(pipe.m);
            pipe.stop = true;
            pipe.cv.notify_all();
            break;
        }
        const auto now = Clock::now();
        if (progress && now - last_report > std::chrono::milliseconds(250)) {
            last_report = now;
            progress(state);
        }
    }
    {
        std::lock_guard<std::mutex> lock(pipe.m);
        pipe.stop = true;
        pipe.cv.notify_all();
    }
    reader.join();
    ::close(src);

    auto discard = [&] {
        ::close(out);
        ::unlink(part.c_str());
    };
    if (cancelled) {
        discard();
        throw Cancelled{};
    }
    if (pipe.read_error) {
        discard();
        throw Abort{"the card stopped responding while reading " + file.rel + ": " + errno_text(pipe.read_error)};
    }
    if (write_error) {
        discard();
        throw Abort{write_error == ENOSPC ? "the backup drive is full" : "cannot write to the backup drive: " + errno_text(write_error)};
    }
    if (::fsync(out) != 0) {
        const int err = errno;
        discard();
        throw Abort{"cannot flush the copy to the backup drive: " + errno_text(err)};
    }
    if (opt_.after_write) opt_.after_write(file.rel, part, attempt);

    struct stat ps{};
    const uint64_t landed = ::fstat(out, &ps) == 0 ? static_cast<uint64_t>(ps.st_size) : 0;
    if (pipe.read_total != file.size || landed != file.size) {
        discard();
        *why = "size mismatch on " + file.rel + " (card " + std::to_string(file.size) + ", read " +
               std::to_string(pipe.read_total) + ", copy " + std::to_string(landed) + ")";
        return false;
    }
    const std::string source_sha = source_hash.finish_hex();

    if (opt_.verify == VerifyMode::Sha256) {
        // Re-read what actually landed on the drive, not what is still in RAM.
        ::close(out);
        const int back = ::open(part.c_str(), O_RDONLY | O_CLOEXEC);
        if (back < 0) {
            const int err = errno;
            ::unlink(part.c_str());
            throw Abort{"cannot read back the copy on the backup drive: " + errno_text(err)};
        }
        ::posix_fadvise(back, 0, 0, POSIX_FADV_DONTNEED);
        state.phase = Phase::Verifying;
        state.file_done = 0;
        Sha256 copy_hash;
        auto& buf = pipe.data[0];
        int err = 0;
        uint64_t total = 0;
        for (;;) {
            const ssize_t n = ::read(back, buf.data(), buf.size());
            if (n < 0) {
                if (errno == EINTR) continue;
                err = errno;
                break;
            }
            if (n == 0) break;
            copy_hash.update(buf.data(), static_cast<size_t>(n));
            ::posix_fadvise(back, static_cast<off_t>(total), n, POSIX_FADV_DONTNEED);
            total += static_cast<uint64_t>(n);
            state.file_done = total;
            if (cancel && cancel->load()) {
                ::close(back);
                ::unlink(part.c_str());
                throw Cancelled{};
            }
            const auto now = Clock::now();
            if (progress && now - last_report > std::chrono::milliseconds(250)) {
                last_report = now;
                progress(state);
            }
        }
        ::close(back);
        state.phase = Phase::Copying;
        if (err) {
            ::unlink(part.c_str());
            throw Abort{"cannot read back the copy on the backup drive: " + errno_text(err)};
        }
        if (copy_hash.finish_hex() != source_sha || total != file.size) {
            ::unlink(part.c_str());
            *why = "checksum mismatch on " + file.rel;
            return false;
        }
    } else {
        ::close(out);
    }

    const struct timespec times[2] = {{static_cast<time_t>(file.mtime), 0}, {static_cast<time_t>(file.mtime), 0}};
    ::utimensat(AT_FDCWD, part.c_str(), times, 0);  // best effort: the manifest has the real mtime anyway
    *sha_out = source_sha;
    return true;
}

OffloadResult Offloader::run(const ProgressFn& progress, const std::atomic<bool>* cancel) {
    OffloadResult result;
    const auto started = Clock::now();
    const std::time_t started_wall = std::time(nullptr);
    result.job_id = job_stamp(started_wall);
    result.dest_folder = template_base();

    // Every report carries the effective rate so far: bytes copied over wall time, verify included.
    const ProgressFn report = [&](const OffloadProgress& p) {
        if (!progress) return;
        OffloadProgress copy = p;
        const double secs = std::chrono::duration<double>(Clock::now() - started).count();
        copy.bytes_per_second = secs > 1 ? static_cast<double>(copy.bytes_done) / secs : 0;
        progress(copy);
    };
    OffloadProgress state;
    state.phase = Phase::Scanning;
    report(state);

    const OffloadPlan plan = plan_internal(true);
    result.files_total = plan.all.size();
    if (!plan.ok) {
        // Refused before anything was written to the drive.
        result.status = JobStatus::Failed;
        result.error = plan.error;
        state.phase = Phase::Done;
        report(state);
        return result;
    }

    const std::string state_dir = join(opt_.dest_root, kStateDir);
    int lock_fd = -1;
    Manifest manifest;
    bool state_ready = false;
    try {
        if (::mkdir(state_dir.c_str(), 0755) != 0 && errno != EEXIST)
            throw Abort{"cannot write to the backup drive: " + errno_text(errno)};
        lock_fd = ::open(join(state_dir, "lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (lock_fd < 0) throw Abort{"cannot write to the backup drive: " + errno_text(errno)};
        if (::flock(lock_fd, LOCK_EX | LOCK_NB) != 0) throw Abort{"another copy to this drive is already running"};
        state_ready = true;
        std::string error;
        if (!manifest.load(join(state_dir, "manifest.jsonl"), &error)) throw Abort{error};

        // Leftover .part files from a job that was cut off: never finished, never recorded. Remove them.
        const std::string base = template_base();
        if (!base.empty()) {
            std::error_code ec;
            const fs::path root = fs::path(join(opt_.dest_root, base));
            if (fs::is_directory(root, ec)) {
                for (auto it = fs::recursive_directory_iterator(root, ec); !ec && it != fs::recursive_directory_iterator();
                     it.increment(ec)) {
                    if (it->is_regular_file(ec) && !it->is_symlink(ec) && ends_with(it->path().filename().string(), ".part")) {
                        if (fs::remove(it->path(), ec)) ++result.stale_parts_removed;
                    }
                }
            }
        }

        for (const auto& item : plan.adopt) {
            ManifestRecord r{opt_.card_id, item.file.rel, item.file.size, item.file.mtime,
                             fs::path(item.target).lexically_relative(opt_.dest_root).string(), "", result.job_id};
            if (!manifest.append(r, &error)) throw Abort{error};
        }
        result.skipped = plan.known + plan.adopt.size();

        state.phase = Phase::Copying;
        state.files_total = plan.todo.size();
        state.bytes_total = plan.todo_bytes;
        for (size_t i = 0; i < plan.todo.size(); ++i) {
            if (cancel && cancel->load()) throw Cancelled{};
            const auto& item = plan.todo[i];
            state.file_index = i + 1;
            state.current = item.file.rel;
            state.file_size = item.file.size;
            state.file_done = 0;
            const uint64_t bytes_before = state.bytes_done;
            report(state);

            const bool healing = !item.heal.empty();
            std::string target = healing ? item.heal : free_name(item.target);
            std::error_code ec;
            fs::create_directories(dirname_of(target), ec);
            if (ec) throw Abort{"cannot create a folder on the backup drive: " + ec.message()};

            std::string sha, why;
            bool ok = false;
            for (int attempt = 1; attempt <= 2 && !ok; ++attempt) {
                state.bytes_done = bytes_before;
                ok = copy_file(item, target, &sha, &why, attempt, report, state, cancel);
                if (!ok && attempt == 1) ++result.retried;
            }
            if (!ok) {
                ++result.failed;
                if (result.error.empty()) result.error = why;
                state.bytes_done = bytes_before + item.file.size;  // keep the bar honest
                continue;
            }

            // Final name. Normal case: RENAME_NOREPLACE, so a file that appeared meanwhile is never replaced.
            const std::string part = target + ".part";
            for (;;) {
                if (healing) {
                    struct stat ts{};
                    const bool still_short = ::lstat(target.c_str(), &ts) != 0 ||
                                             (S_ISREG(ts.st_mode) && static_cast<uint64_t>(ts.st_size) < item.file.size);
                    if (still_short && ::rename(part.c_str(), target.c_str()) == 0) {
                        ++result.healed;
                        break;
                    }
                    if (!still_short) {  // something else is there now: keep it, use a free name
                        const std::string other = free_name(item.target);
                        if (::renameat2(AT_FDCWD, part.c_str(), AT_FDCWD, other.c_str(), RENAME_NOREPLACE) == 0) {
                            target = other;
                            break;
                        }
                    }
                    const int err = errno;
                    ::unlink(part.c_str());
                    throw Abort{"cannot rename the copy on the backup drive: " + errno_text(err)};
                }
                if (::renameat2(AT_FDCWD, part.c_str(), AT_FDCWD, target.c_str(), RENAME_NOREPLACE) == 0) break;
                if (errno == EEXIST) {
                    // Someone took the name; move to the next free name. The .part stays where it is.
                    const std::string next = free_name(target);
                    if (::renameat2(AT_FDCWD, part.c_str(), AT_FDCWD, next.c_str(), RENAME_NOREPLACE) == 0) {
                        target = next;
                        break;
                    }
                    if (errno == EEXIST) continue;
                }
                if (errno == EINVAL || errno == ENOSYS) {
                    // Filesystem without RENAME_NOREPLACE: check, then rename (small race, single writer).
                    if (path_exists(target)) target = free_name(target);
                    if (::rename(part.c_str(), target.c_str()) == 0) break;
                }
                const int err = errno;
                ::unlink(part.c_str());
                throw Abort{"cannot rename the copy on the backup drive: " + errno_text(err)};
            }
            if (!sync_directory(dirname_of(target)))
                throw Abort{"cannot flush a folder on the backup drive: " + errno_text(errno)};

            ManifestRecord r{opt_.card_id, item.file.rel, item.file.size, item.file.mtime,
                             fs::path(target).lexically_relative(opt_.dest_root).string(),
                             sha, result.job_id};
            if (!manifest.append(r, &error)) throw Abort{error};
            ++result.copied;
            result.bytes_copied += item.file.size;
            state.bytes_done = bytes_before + item.file.size;
        }

        state.phase = Phase::Finishing;
        report(state);
        const int dfd = ::open(opt_.dest_root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (dfd >= 0) {
            ::syncfs(dfd);
            ::close(dfd);
        }
        result.status = result.failed ? JobStatus::Errors : JobStatus::Ok;
    } catch (const Abort& abort) {
        result.status = JobStatus::Failed;
        result.error = abort.message;
    } catch (const Cancelled&) {
        result.status = JobStatus::Cancelled;
        result.error = "stopped before it finished";
    }

    result.seconds = std::chrono::duration<double>(Clock::now() - started).count();
    if (state_ready) {
        // Job history next to the manifest. Best effort: the drive may be the thing that failed.
        nlohmann::json j = {{"job", result.job_id}, {"started", static_cast<int64_t>(started_wall)},
                            {"finished", static_cast<int64_t>(std::time(nullptr))}, {"card", opt_.card_id},
                            {"label", opt_.card_label}, {"status", status_name(result.status)},
                            {"error", result.error}, {"files_total", result.files_total},
                            {"copied", result.copied}, {"skipped", result.skipped}, {"failed", result.failed},
                            {"healed", result.healed}, {"retried", result.retried},
                            {"stale_parts_removed", result.stale_parts_removed}, {"bytes", result.bytes_copied},
                            {"seconds", result.seconds},
                            {"verify", opt_.verify == VerifyMode::Sha256 ? "sha256" : "size"}};
        if (FILE* f = std::fopen(join(state_dir, "jobs.jsonl").c_str(), "a")) {
            std::fprintf(f, "%s\n", j.dump().c_str());
            std::fflush(f);
            ::fsync(::fileno(f));
            std::fclose(f);
        }
    }
    if (lock_fd >= 0) ::close(lock_fd);  // releases the flock
    state.phase = Phase::Done;
    report(state);
    return result;
}

} // namespace model
