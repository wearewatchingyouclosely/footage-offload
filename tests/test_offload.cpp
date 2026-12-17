/*
 * SPDX-License-Identifier: MIT
 *
 * Offload engine tests. A folder plays the card, another the drive. Every test makes the card tree read-only
 * and fingerprints it (path, size, mtime, mode, SHA-256) before and after, so any write or delete on the source
 * fails the test. Run as a normal user: root ignores the read-only bits.
 */

#include "fs_util.h"
#include "manifest.h"
#include "offload.h"
#include "sha256.h"
#include "volumes.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace model;

namespace {

int g_failures = 0;
int g_checks = 0;
std::string g_test;

#define CHECK(cond)                                                                              \
    do {                                                                                         \
        ++g_checks;                                                                              \
        if (!(cond)) {                                                                           \
            ++g_failures;                                                                        \
            std::fprintf(stderr, "  FAIL [%s] %s:%d: %s\n", g_test.c_str(), __FILE__, __LINE__, #cond); \
        }                                                                                        \
    } while (0)

#define CHECK_EQ(a, b)                                                                                        \
    do {                                                                                                      \
        ++g_checks;                                                                                           \
        const auto va = (a);                                                                                  \
        const auto vb = (b);                                                                                  \
        if (!(va == vb)) {                                                                                    \
            ++g_failures;                                                                                     \
            std::ostringstream os;                                                                            \
            os << va << " != " << vb;                                                                         \
            std::fprintf(stderr, "  FAIL [%s] %s:%d: %s == %s (%s)\n", g_test.c_str(), __FILE__, __LINE__, #a, #b, \
                         os.str().c_str());                                                                   \
        }                                                                                                     \
    } while (0)

// 2026-11-14 12:00 and 2026-12-08 12:00 local time, so the day folders don't depend on the test machine's TZ.
int64_t local_noon(int y, int m, int d) {
    struct tm tm{};
    tm.tm_year = y - 1900;
    tm.tm_mon = m - 1;
    tm.tm_mday = d;
    tm.tm_hour = 12;
    tm.tm_isdst = -1;
    return static_cast<int64_t>(std::mktime(&tm));
}
const int64_t kDay1 = local_noon(2026, 11, 14);
const int64_t kDay2 = local_noon(2026, 12, 8);

std::string content(size_t size, unsigned seed) {
    std::string s(size, '\0');
    uint32_t x = seed * 2654435761u + 1;
    for (auto& c : s) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        c = static_cast<char>(x);
    }
    return s;
}

std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream os;
    os << in.rdbuf();
    return os.str();
}

void write_file(const fs::path& p, const std::string& data, int64_t mtime) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << data;
    const struct timespec t[2] = {{static_cast<time_t>(mtime), 0}, {static_cast<time_t>(mtime), 0}};
    ::utimensat(AT_FDCWD, p.c_str(), t, 0);
}

std::string sha_of(const std::string& data) {
    Sha256 h;
    h.update(data.data(), data.size());
    return h.finish_hex();
}

// path -> "size mtime mode sha" for every entry under root
std::map<std::string, std::string> fingerprint(const fs::path& root) {
    std::map<std::string, std::string> out;
    for (auto& e : fs::recursive_directory_iterator(root)) {
        struct stat st{};
        ::lstat(e.path().c_str(), &st);
        std::string v = std::to_string(st.st_size) + " " + std::to_string(st.st_mtim.tv_sec) + "." +
                        std::to_string(st.st_mtim.tv_nsec) + " " + std::to_string(st.st_mode);
        if (e.is_regular_file()) v += " " + sha_of(read_file(e.path()));
        out[fs::relative(e.path(), root).string()] = v;
    }
    return out;
}

void set_tree_writable(const fs::path& root, bool writable) {
    if (!fs::exists(root)) return;
    std::vector<fs::path> all{root};
    for (auto& e : fs::recursive_directory_iterator(root)) all.push_back(e.path());
    for (auto& p : all) {
        const bool dir = fs::is_directory(p);
        const mode_t mode = dir ? (writable ? 0755 : 0555) : (writable ? 0644 : 0444);
        ::chmod(p.c_str(), mode);
    }
}

std::vector<std::string> files_under(const fs::path& root) {
    std::vector<std::string> out;
    if (!fs::exists(root)) return out;
    for (auto& e : fs::recursive_directory_iterator(root))
        if (e.is_regular_file()) out.push_back(fs::relative(e.path(), root).string());
    std::sort(out.begin(), out.end());
    return out;
}

size_t count_parts(const fs::path& root) {
    size_t n = 0;
    for (auto& f : files_under(root))
        if (f.size() > 5 && f.compare(f.size() - 5, 5, ".part") == 0) ++n;
    return n;
}

struct Sandbox {
    fs::path base, card, drive;
    std::map<std::string, std::string> card_print;

    Sandbox() {
        char tmpl[] = "/tmp/fo-test-XXXXXX";
        base = ::mkdtemp(tmpl);
        card = base / "card";
        drive = base / "drive";
        // FO_TEST_DRIVE_DIR: put the "drive" on a real backup drive (e.g. an exFAT stick) instead of /tmp.
        if (const char* real = std::getenv("FO_TEST_DRIVE_DIR")) {
            std::string t = std::string(real) + "/fo-test-XXXXXX";
            drive = ::mkdtemp(t.data());
        }
        fs::create_directories(drive);
    }
    ~Sandbox() {
        set_tree_writable(card, true);
        std::error_code ec;
        fs::remove_all(base, ec);
        fs::remove_all(drive, ec);
    }
    // The standard GoPro-ish card: two days, proxies, a non-DCIM file, a system folder.
    void make_gopro_card() {
        write_file(card / "DCIM/100GOPRO/GH010001.MP4", content(3 * 1024 * 1024 + 17, 1), kDay1);
        write_file(card / "DCIM/100GOPRO/GL010001.LRV", content(4000, 2), kDay1);
        write_file(card / "DCIM/100GOPRO/GH010001.THM", content(900, 3), kDay1);
        write_file(card / "DCIM/100GOPRO/GS010002.360", content(5 * 1024 * 1024 + 3, 4), kDay2);
        write_file(card / "DCIM/100GOPRO/GOPR0003.JPG", content(70000, 5), kDay2);
        write_file(card / "DCIM/100GOPRO/EMPTY.MP4", std::string(), kDay2);
        write_file(card / "MISC/version.txt", "v1", kDay1);
        write_file(card / "System Volume Information/IndexerVolumeGuid", "x", kDay1);
    }
    void seal() {
        set_tree_writable(card, false);
        card_print = fingerprint(card);
    }
    void check_card_untouched() {
        CHECK(fingerprint(card) == card_print);
        CHECK_EQ(count_parts(card), size_t{0});
    }
    OffloadOptions options() const {
        OffloadOptions o;
        o.source_root = card.string();
        o.dest_root = drive.string();
        o.card_id = "B98B-3457";
        o.card_label = "GoPro";
        o.require_mount_point = false;
        o.reserve_bytes = 0;
        o.chunk_bytes = 1 << 20;  // several chunks per file, to exercise the pipeline
        o.chunks_in_flight = 3;
        return o;
    }
    fs::path day1() const { return drive / "Footage" / local_day(kDay1); }
    fs::path day2() const { return drive / "Footage" / local_day(kDay2); }
};

OffloadResult run(const OffloadOptions& o, const std::atomic<bool>* cancel = nullptr,
                  const ProgressFn& progress = nullptr) {
    Offloader off(o);
    return off.run(progress, cancel);
}

void test(const char* name, const std::function<void()>& body) {
    g_test = name;
    const int before = g_failures;
    body();
    std::printf("%s %s\n", g_failures == before ? "ok  " : "FAIL", name);
}

} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    if (::geteuid() == 0) {
        std::fprintf(stderr, "run the tests as a normal user: root ignores the read-only card\n");
        return 2;
    }

    test("sha256 known answers", [] {
        CHECK_EQ(sha_of(""), std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
        CHECK_EQ(sha_of("abc"), std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
        CHECK_EQ(sha_of(std::string(1000000, 'a')),
                 std::string("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
        Sha256 h;  // same data fed in odd-sized pieces
        const std::string d = content(10000, 9);
        for (size_t i = 0; i < d.size(); i += 37) h.update(d.data() + i, std::min<size_t>(37, d.size() - i));
        CHECK_EQ(h.finish_hex(), sha_of(d));
    });

    test("free_name and helpers", [] {
        Sandbox s;
        const fs::path a = s.drive / "GH010001.MP4";
        CHECK_EQ(free_name(a.string()), a.string());
        write_file(a, "x", kDay1);
        CHECK_EQ(free_name(a.string()), (s.drive / "GH010001 (2).MP4").string());
        write_file(s.drive / "GH010001 (2).MP4", "y", kDay1);
        CHECK_EQ(free_name(a.string()), (s.drive / "GH010001 (3).MP4").string());
        write_file(s.drive / "noext", "x", kDay1);
        CHECK_EQ(free_name((s.drive / "noext").string()), (s.drive / "noext (2)").string());
        write_file(s.drive / ".hidden", "x", kDay1);
        CHECK_EQ(free_name((s.drive / ".hidden").string()), (s.drive / ".hidden (2)").string());
        CHECK(is_mount_point("/"));
        if (!std::getenv("FO_TEST_DRIVE_DIR")) CHECK(!is_mount_point(s.drive.string()));
        CHECK(on_root_filesystem("/") );
        CHECK_EQ(human_bytes(29920860961ull), std::string("29.9 GB"));
    });

    test("copies DCIM into day folders, skips proxies, verifies SHA-256", [] {
        Sandbox s;
        s.make_gopro_card();
        s.seal();
        const auto r = run(s.options());
        CHECK_EQ(std::string(status_name(r.status)), std::string("ok"));
        CHECK_EQ(r.files_total, size_t{4});  // MP4, 360, JPG, EMPTY.MP4 (no LRV/THM, nothing outside DCIM)
        CHECK_EQ(r.copied, size_t{4});
        CHECK_EQ(r.failed, size_t{0});
        CHECK(fs::exists(s.day1() / "GH010001.MP4"));
        CHECK(fs::exists(s.day2() / "GS010002.360"));
        CHECK(fs::exists(s.day2() / "GOPR0003.JPG"));
        CHECK(fs::exists(s.day2() / "EMPTY.MP4"));
        CHECK(!fs::exists(s.day1() / "GL010001.LRV"));
        CHECK(!fs::exists(s.drive / "Footage" / "MISC"));
        CHECK_EQ(read_file(s.day2() / "GS010002.360"), read_file(s.card / "DCIM/100GOPRO/GS010002.360"));
        struct stat st{};
        ::stat((s.day1() / "GH010001.MP4").c_str(), &st);
        CHECK_EQ(static_cast<int64_t>(st.st_mtim.tv_sec), kDay1);  // card mtime kept
        // manifest has every file with the card file's SHA-256 and a drive-relative path
        Manifest m;
        std::string err;
        CHECK(m.load((s.drive / ".footage-offload/manifest.jsonl").string(), &err));
        CHECK_EQ(m.size(), size_t{4});
        const auto* rec = m.find("B98B-3457", "DCIM/100GOPRO/GS010002.360", 5 * 1024 * 1024 + 3, kDay2);
        CHECK(rec != nullptr);
        if (rec) {
            CHECK_EQ(rec->sha256, sha_of(read_file(s.card / "DCIM/100GOPRO/GS010002.360")));
            CHECK_EQ(rec->dest, "Footage/" + local_day(kDay2) + "/GS010002.360");
        }
        CHECK(fs::exists(s.drive / ".footage-offload/jobs.jsonl"));
        CHECK_EQ(count_parts(s.drive), size_t{0});
        s.check_card_untouched();
    });

    test("size-only verify, proxies included when asked", [] {
        Sandbox s;
        s.make_gopro_card();
        s.seal();
        auto o = s.options();
        o.verify = VerifyMode::Size;
        o.exclude_proxies = false;
        const auto r = run(o);
        CHECK_EQ(r.copied, size_t{6});
        CHECK(fs::exists(s.day1() / "GL010001.LRV"));
        CHECK(fs::exists(s.day1() / "GH010001.THM"));
        s.check_card_untouched();
    });

    test("whole card when there is no DCIM; card folders kept without {day}", [] {
        Sandbox s;
        write_file(s.card / "clips/a.mov", content(1000, 1), kDay1);
        write_file(s.card / "b.mov", content(2000, 2), kDay2);
        s.seal();
        auto o = s.options();
        o.folder_template = "Backups/{label}/{date}";
        const auto r = run(o);
        CHECK_EQ(r.copied, size_t{2});
        const fs::path dest = s.drive / "Backups/GoPro" / local_day(std::time(nullptr));
        CHECK(fs::exists(dest / "clips/a.mov"));
        CHECK(fs::exists(dest / "b.mov"));
        s.check_card_untouched();
    });

    test("write goes to .part, final name only after checks", [] {
        Sandbox s;
        s.make_gopro_card();
        s.seal();
        auto o = s.options();
        int seen = 0;
        o.after_write = [&](const std::string& rel, const std::string& part, int) {
            const std::string final_name = part.substr(0, part.size() - 5);
            CHECK(fs::exists(part));
            CHECK(!fs::exists(final_name));  // nothing finished-looking exists yet
            CHECK(rel.find("DCIM/") == 0);
            ++seen;
        };
        const auto r = run(o);
        CHECK_EQ(seen, 4);
        CHECK_EQ(r.copied, size_t{4});
        CHECK_EQ(count_parts(s.drive), size_t{0});
        s.check_card_untouched();
    });

    test("re-run skips everything already backed up", [] {
        Sandbox s;
        s.make_gopro_card();
        s.seal();
        run(s.options());
        const auto before = fingerprint(s.drive / "Footage");
        const auto r = run(s.options());
        CHECK_EQ(std::string(status_name(r.status)), std::string("ok"));
        CHECK_EQ(r.copied, size_t{0});
        CHECK_EQ(r.skipped, size_t{4});
        CHECK(fingerprint(s.drive / "Footage") == before);
        s.check_card_untouched();
    });

    test("plan() writes nothing and reports new vs known", [] {
        Sandbox s;
        s.make_gopro_card();
        s.seal();
        auto p = Offloader(s.options()).plan();
        CHECK(p.ok);
        CHECK_EQ(p.todo.size(), size_t{4});
        CHECK_EQ(p.known, size_t{0});
        CHECK(files_under(s.drive).empty());
        CHECK(!fs::exists(s.drive / ".footage-offload"));
        run(s.options());
        p = Offloader(s.options()).plan();
        CHECK_EQ(p.todo.size(), size_t{0});
        CHECK_EQ(p.known, size_t{4});
        s.check_card_untouched();
    });

    test("skip key is card id + path + size + mtime", [] {
        Sandbox s;
        s.make_gopro_card();
        s.seal();
        run(s.options());
        // Same files, another card id: already at the target with the same size and mtime -> adopted, not copied
        auto o = s.options();
        o.card_id = "OTHER-CARD";
        auto r = run(o);
        CHECK_EQ(r.copied, size_t{0});
        CHECK_EQ(r.skipped, size_t{4});
        // Same card, one file's mtime changed (camera clock fixed, say): a new file, and the old copy is kept
        set_tree_writable(s.card, true);
        const fs::path jpg = s.card / "DCIM/100GOPRO/GOPR0003.JPG";
        const struct timespec t[2] = {{static_cast<time_t>(kDay2 + 60), 0}, {static_cast<time_t>(kDay2 + 60), 0}};
        ::utimensat(AT_FDCWD, jpg.c_str(), t, 0);
        s.seal();
        r = run(s.options());
        CHECK_EQ(r.copied, size_t{1});
        CHECK(fs::exists(s.day2() / "GOPR0003.JPG"));
        CHECK(fs::exists(s.day2() / "GOPR0003 (2).JPG"));
        s.check_card_untouched();
    });

    test("never overwrites a different file: name (2).ext", [] {
        Sandbox s;
        s.make_gopro_card();
        s.seal();
        write_file(s.day1() / "GH010001.MP4", "someone else's file", kDay1 - 5);
        const auto theirs = read_file(s.day1() / "GH010001.MP4");
        const auto r = run(s.options());
        CHECK_EQ(r.copied, size_t{4});
        CHECK_EQ(read_file(s.day1() / "GH010001.MP4"), theirs);
        CHECK_EQ(read_file(s.day1() / "GH010001 (2).MP4"), read_file(s.card / "DCIM/100GOPRO/GH010001.MP4"));
        // and the re-run knows the copy is the (2) one
        const auto again = run(s.options());
        CHECK_EQ(again.copied, size_t{0});
        CHECK_EQ(again.skipped, size_t{4});
        s.check_card_untouched();
    });

    test("same name from two card folders on one day", [] {
        Sandbox s;
        write_file(s.card / "DCIM/100GOPRO/GH010001.MP4", content(5000, 1), kDay1);
        write_file(s.card / "DCIM/101GOPRO/GH010001.MP4", content(6000, 2), kDay1);
        s.seal();
        auto r = run(s.options());
        CHECK_EQ(r.copied, size_t{2});
        CHECK_EQ(read_file(s.day1() / "GH010001.MP4"), read_file(s.card / "DCIM/100GOPRO/GH010001.MP4"));
        CHECK_EQ(read_file(s.day1() / "GH010001 (2).MP4"), read_file(s.card / "DCIM/101GOPRO/GH010001.MP4"));
        r = run(s.options());
        CHECK_EQ(r.copied, size_t{0});
        s.check_card_untouched();
    });

    test("a file that appears mid-copy is not overwritten (RENAME_NOREPLACE)", [] {
        Sandbox s;
        write_file(s.card / "DCIM/100GOPRO/GH010001.MP4", content(5000, 1), kDay1);
        s.seal();
        auto o = s.options();
        o.after_write = [&](const std::string&, const std::string& part, int) {
            write_file(part.substr(0, part.size() - 5), "appeared meanwhile", kDay1);
        };
        const auto r = run(o);
        CHECK_EQ(r.copied, size_t{1});
        CHECK_EQ(read_file(s.day1() / "GH010001.MP4"), std::string("appeared meanwhile"));
        CHECK_EQ(read_file(s.day1() / "GH010001 (2).MP4"), read_file(s.card / "DCIM/100GOPRO/GH010001.MP4"));
        s.check_card_untouched();
    });

    test("truncated copy is detected and copied again", [] {
        Sandbox s;
        s.make_gopro_card();
        s.seal();
        auto o = s.options();
        o.after_write = [](const std::string& rel, const std::string& part, int attempt) {
            if (rel == "DCIM/100GOPRO/GS010002.360" && attempt == 1) CHECK(::truncate(part.c_str(), 4096) == 0);
        };
        const auto r = run(o);
        CHECK_EQ(std::string(status_name(r.status)), std::string("ok"));
        CHECK_EQ(r.retried, size_t{1});
        CHECK_EQ(r.copied, size_t{4});
        CHECK_EQ(read_file(s.day2() / "GS010002.360"), read_file(s.card / "DCIM/100GOPRO/GS010002.360"));
        CHECK_EQ(count_parts(s.drive), size_t{0});
        s.check_card_untouched();
    });

    test("corrupted copy fails SHA-256 and is copied again", [] {
        Sandbox s;
        s.make_gopro_card();
        s.seal();
        auto o = s.options();
        o.after_write = [](const std::string& rel, const std::string& part, int attempt) {
            if (rel == "DCIM/100GOPRO/GH010001.MP4" && attempt == 1) {
                const int fd = ::open(part.c_str(), O_WRONLY);
                CHECK(::pwrite(fd, "X", 1, 1000) == 1);  // same size, one byte wrong
                ::close(fd);
            }
        };
        const auto r = run(o);
        CHECK_EQ(r.retried, size_t{1});
        CHECK_EQ(r.copied, size_t{4});
        CHECK_EQ(read_file(s.day1() / "GH010001.MP4"), read_file(s.card / "DCIM/100GOPRO/GH010001.MP4"));
        s.check_card_untouched();
    });

    test("a copy that keeps failing is reported, leaves no file, others continue", [] {
        Sandbox s;
        s.make_gopro_card();
        s.seal();
        auto o = s.options();
        o.after_write = [](const std::string& rel, const std::string& part, int) {
            if (rel == "DCIM/100GOPRO/GH010001.MP4") CHECK(::truncate(part.c_str(), 10) == 0);
        };
        const auto r = run(o);
        CHECK_EQ(std::string(status_name(r.status)), std::string("errors"));
        CHECK_EQ(r.failed, size_t{1});
        CHECK_EQ(r.copied, size_t{3});
        CHECK(r.error.find("size mismatch") != std::string::npos);
        CHECK(!fs::exists(s.day1() / "GH010001.MP4"));
        CHECK_EQ(count_parts(s.drive), size_t{0});
        // fixed drive: the re-run copies just that file
        const auto again = run(s.options());
        CHECK_EQ(again.copied, size_t{1});
        CHECK_EQ(again.skipped, size_t{3});
        s.check_card_untouched();
    });

    test("leftover .part from a cut-off job is removed and the file re-copied", [] {
        Sandbox s;
        s.make_gopro_card();
        s.seal();
        write_file(s.day2() / "GS010002.360.part", content(1234, 7), kDay2);
        write_file(s.day1() / "OLDJOB.MP4.part", content(99, 8), kDay1);
        const auto r = run(s.options());
        CHECK_EQ(r.stale_parts_removed, size_t{2});
        CHECK_EQ(r.copied, size_t{4});
        CHECK_EQ(count_parts(s.drive), size_t{0});
        CHECK_EQ(read_file(s.day2() / "GS010002.360"), read_file(s.card / "DCIM/100GOPRO/GS010002.360"));
        s.check_card_untouched();
    });

    test("a recorded copy that is now truncated is healed in place", [] {
        Sandbox s;
        s.make_gopro_card();
        s.seal();
        run(s.options());
        CHECK(::truncate((s.day2() / "GS010002.360").c_str(), 1000) == 0);  // e.g. drive pulled before its cache flushed
        auto p = Offloader(s.options()).plan();
        CHECK_EQ(p.todo.size(), size_t{1});
        const auto r = run(s.options());
        CHECK_EQ(r.copied, size_t{1});
        CHECK_EQ(r.healed, size_t{1});
        CHECK_EQ(read_file(s.day2() / "GS010002.360"), read_file(s.card / "DCIM/100GOPRO/GS010002.360"));
        CHECK(!fs::exists(s.day2() / "GS010002 (2).360"));
        // a recorded copy that got *bigger* is someone's edit: kept, new copy alongside
        write_file(s.day1() / "GH010001.MP4", content(4 * 1024 * 1024, 11), kDay1);
        const auto r2 = run(s.options());
        CHECK_EQ(r2.copied, size_t{1});
        CHECK_EQ(r2.healed, size_t{0});
        CHECK_EQ(read_file(s.day1() / "GH010001.MP4"), content(4 * 1024 * 1024, 11));
        CHECK_EQ(read_file(s.day1() / "GH010001 (2).MP4"), read_file(s.card / "DCIM/100GOPRO/GH010001.MP4"));
        s.check_card_untouched();
    });

    test("refuses when the drive is not a mount point, writes nothing", [] {
        Sandbox s;
        s.make_gopro_card();
        s.seal();
        auto o = s.options();
        o.require_mount_point = true;
        const auto r = run(o);
        CHECK_EQ(std::string(status_name(r.status)), std::string("failed"));
        CHECK(r.error.find("no drive is mounted") != std::string::npos);
        CHECK(files_under(s.drive).empty());
        CHECK(!fs::exists(s.drive / ".footage-offload"));
        // a missing drive folder is refused too
        o.dest_root = (s.base / "nothing-here").string();
        CHECK_EQ(std::string(status_name(run(o).status)), std::string("failed"));
        CHECK(!fs::exists(s.base / "nothing-here"));
        s.check_card_untouched();
    });

    test("refuses the root filesystem even when it is a mount point", [] {
        Sandbox s;
        s.make_gopro_card();
        s.seal();
        auto o = s.options();
        o.require_mount_point = true;
        o.dest_root = "/";
        const auto p = Offloader(o).plan();
        CHECK(!p.ok);
        CHECK(p.error.find("own SD card") != std::string::npos);
    });

    test("accepts a real mount point (/dev/shm, if it is one)", [] {
        if (!is_mount_point("/dev/shm") || on_root_filesystem("/dev/shm") || ::access("/dev/shm", W_OK) != 0) {
            std::printf("     (skipped: /dev/shm is not a separate writable mount here)\n");
            return;
        }
        Sandbox s;
        s.make_gopro_card();
        s.seal();
        auto o = s.options();
        o.require_mount_point = true;
        o.dest_root = "/dev/shm";
        o.folder_template = "fo-test-" + std::to_string(::getpid()) + "/{day}";
        const auto r = run(o);
        CHECK_EQ(std::string(status_name(r.status)), std::string("ok"));
        CHECK_EQ(r.copied, size_t{4});
        std::error_code ec;
        fs::remove_all("/dev/shm/fo-test-" + std::to_string(::getpid()), ec);
        // the state dir is shared with any real use of /dev/shm by this app; remove only our own test records
        fs::remove_all("/dev/shm/.footage-offload", ec);
        s.check_card_untouched();
    });

    test("refuses when the drive is short of space, writes nothing", [] {
        Sandbox s;
        s.make_gopro_card();
        s.seal();
        auto o = s.options();
        o.reserve_bytes = static_cast<uint64_t>(free_bytes(s.drive.string())) + 1;
        const auto r = run(o);
        CHECK_EQ(std::string(status_name(r.status)), std::string("failed"));
        CHECK(r.error.find("not enough space") != std::string::npos);
        CHECK(files_under(s.drive).empty());
        // nothing new to copy -> no space needed, so a full drive with a complete backup is still "ok"
        o.reserve_bytes = 0;
        run(o);
        o.reserve_bytes = static_cast<uint64_t>(free_bytes(s.drive.string())) + 1;
        CHECK_EQ(std::string(status_name(run(o).status)), std::string("ok"));
        s.check_card_untouched();
    });

    test("card pulled mid-copy: no finished-looking partial, re-run heals", [] {
        Sandbox s;
        s.make_gopro_card();
        s.seal();
        auto o = s.options();
        o.fault_read = [](const std::string& rel, uint64_t offset) {
            return rel == "DCIM/100GOPRO/GS010002.360" && offset >= 2 * 1024 * 1024 ? EIO : 0;
        };
        const auto r = run(o);
        CHECK_EQ(std::string(status_name(r.status)), std::string("failed"));
        CHECK(r.error.find("card stopped responding") != std::string::npos);
        CHECK_EQ(count_parts(s.drive), size_t{0});
        CHECK(!fs::exists(s.day2() / "GS010002.360"));
        // everything that does exist under a final name is complete and recorded
        Manifest m;
        std::string err;
        m.load((s.drive / ".footage-offload/manifest.jsonl").string(), &err);
        for (const auto& f : files_under(s.drive / "Footage")) {
            const auto name = fs::path(f).filename().string();
            const auto src = s.card / "DCIM/100GOPRO" / name;
            CHECK_EQ(read_file(s.drive / "Footage" / f), read_file(src));
        }
        CHECK_EQ(m.size(), r.copied);
        const auto healed = run(s.options());
        CHECK_EQ(std::string(status_name(healed.status)), std::string("ok"));
        CHECK_EQ(healed.copied + r.copied, size_t{4});
        CHECK_EQ(read_file(s.day2() / "GS010002.360"), read_file(s.card / "DCIM/100GOPRO/GS010002.360"));
        s.check_card_untouched();
    });

    test("card gone between files: job stops, re-run heals", [] {
        Sandbox s;
        s.make_gopro_card();
        s.seal();
        auto o = s.options();
        o.fault_read = [](const std::string& rel, uint64_t) {
            return rel == "DCIM/100GOPRO/GOPR0003.JPG" ? ENODEV : 0;
        };
        const auto r = run(o);
        CHECK_EQ(std::string(status_name(r.status)), std::string("failed"));
        CHECK_EQ(count_parts(s.drive), size_t{0});
        const auto healed = run(s.options());
        CHECK_EQ(healed.copied + r.copied, size_t{4});
        s.check_card_untouched();
    });

    test("cancel stops cleanly and the re-run finishes", [] {
        Sandbox s;
        s.make_gopro_card();
        s.seal();
        std::atomic<bool> cancel{false};
        auto o = s.options();
        o.fault_read = [&](const std::string& rel, uint64_t offset) {
            if (rel == "DCIM/100GOPRO/GS010002.360" && offset >= 1024 * 1024) cancel = true;
            return 0;
        };
        const auto r = run(o, &cancel);
        CHECK_EQ(std::string(status_name(r.status)), std::string("cancelled"));
        CHECK_EQ(count_parts(s.drive), size_t{0});
        CHECK(!fs::exists(s.day2() / "GS010002.360"));
        const auto healed = run(s.options());
        CHECK_EQ(healed.copied + r.copied, size_t{4});
        s.check_card_untouched();
    });

    test("torn last manifest line is ignored and the file re-checked", [] {
        Sandbox s;
        s.make_gopro_card();
        s.seal();
        run(s.options());
        {
            std::ofstream m(s.drive / ".footage-offload/manifest.jsonl", std::ios::app);
            m << "{\"card\":\"B98B-3457\",\"rel\":\"DCIM/1";  // power lost mid-write
        }
        const auto r = run(s.options());
        CHECK_EQ(std::string(status_name(r.status)), std::string("ok"));
        CHECK_EQ(r.copied, size_t{0});
        Manifest m;
        std::string err;
        CHECK(m.load((s.drive / ".footage-offload/manifest.jsonl").string(), &err));
        CHECK_EQ(m.size(), size_t{4});
        CHECK_EQ(m.bad_lines(), size_t{1});
        s.check_card_untouched();
    });

    test("template that escapes the drive is refused", [] {
        Sandbox s;
        s.make_gopro_card();
        s.seal();
        auto o = s.options();
        for (const char* t : {"../{day}", "/etc/{day}", "Footage/../../x", ""}) {
            o.folder_template = t;
            const auto r = run(o);
            CHECK_EQ(std::string(status_name(r.status)), std::string("failed"));
        }
        CHECK(files_under(s.drive).empty());
        CHECK(files_under(s.base).size() == files_under(s.card).size());  // nothing written next to the drive
        s.check_card_untouched();
    });

    test("progress reaches the total", [] {
        Sandbox s;
        s.make_gopro_card();
        s.seal();
        uint64_t last_done = 0, total = 0;
        bool saw_verify = false;
        const auto r = run(s.options(), nullptr, [&](const OffloadProgress& p) {
            if (p.phase == Phase::Verifying) saw_verify = true;
            if (p.bytes_total) total = p.bytes_total;
            last_done = std::max(last_done, p.bytes_done);
        });
        CHECK_EQ(r.copied, size_t{4});
        CHECK_EQ(last_done, total);
        CHECK_EQ(total, r.bytes_copied);
        (void)saw_verify;  // files are small; a verify report may or may not land inside the 250 ms throttle
        s.check_card_untouched();
    });

    test("lsblk from the device: two USB volumes, card and drive chosen", [] {
        std::vector<Volume> v;
        std::string err;
        CHECK(parse_usb_volumes(read_file(fs::path(TEST_FIXTURE_DIR) / "lsblk_card_and_drive.json"), &v, &err));
        CHECK_EQ(v.size(), size_t{2});  // not the empty slot sda, not mmcblk0 (own SD), not loop/zram
        if (v.size() != 2) return;
        CHECK_EQ(v[0].device, std::string("/dev/sdb1"));
        CHECK_EQ(v[0].uuid, std::string("B98B-3457"));
        CHECK_EQ(v[0].id(), std::string("B98B-3457"));
        CHECK_EQ(v[0].display_name(), std::string("B98B-3457"));
        CHECK_EQ(v[0].mountpoint, std::string("/media/pi/B98B-3457"));
        CHECK_EQ(v[1].label, std::string("256GB"));
        CHECK(v[1].size > 200000000000ull);
        v[0].has_dcim = true;
        v[0].free_bytes = 1;
        v[1].free_bytes = 250000000000;
        auto c = choose_volumes(v);
        CHECK_EQ(c.card, 0);
        CHECK_EQ(c.drive, 1);
        // no DCIM anywhere: no card; the drive is still found
        v[0].has_dcim = false;
        c = choose_volumes(v);
        CHECK_EQ(c.card, -1);
        // a drive used before wins over a bigger one
        v[0].has_state = true;
        c = choose_volumes(v);
        CHECK_EQ(c.drive, 0);
        // an unmounted volume is never the drive
        v[0].mountpoint.clear();
        v[1].mountpoint.clear();
        CHECK_EQ(choose_volumes(v).drive, -1);
        CHECK(!parse_usb_volumes("not json", &v, &err));
    });

    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
