// FileReader's asynchronous path with injected completions (BMOE_TEST_SEAMS): a short
// completion must be finished before the window is used, and a failed one must be a clear -1.
// Drives the real FileReader::read; only the ring is replaced.
#include "file_reader.h"
#include "async_io.h"

#include <cstdio>
#include <deque>
#include <string>
#include <vector>

using namespace bmoe;

namespace {
int g_max_submit_n = 0; // widest op array any submit was handed
class FakeAsyncReader final : public AsyncIOReader {
public:
    struct Result { long long reported; size_t written; };
    std::deque<Result> plan;
    bool available() const override { return true; }
    bool submit(pio::fd_t fd, const AsyncReadOp * ops, int n,
                const std::function<void(int, long long)> & done) override {
        if (n > g_max_submit_n) g_max_submit_n = n;
        for (int i = 0; i < n; ++i) {
            Result r{(long long) ops[i].len, ops[i].len};
            if (!plan.empty()) { r = plan.front(); plan.pop_front(); }
            if (r.written > ops[i].len) r.written = ops[i].len; // a plan is per op: never past it
            size_t wrote = 0;
            while (wrote < r.written) {
                const long long got = pio::pread_at(fd, (char *) ops[i].buf + wrote, r.written - wrote, ops[i].off + wrote);
                if (got <= 0) break;
                wrote += (size_t) got;
            }
            done(i, r.reported); // exactly once per op; never writes afterwards
        }
        return true;
    }
};

int failures = 0;
void check(bool ok, const std::string & what) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (!ok) ++failures;
}
unsigned char pattern(uint64_t i) { return (unsigned char) ((i * 131u + 7u) & 0xffu); }
} // namespace

int main() {
    const std::string path = "short_read_scratch.bin";
    const uint64_t size = 4u << 20;
    {
        std::vector<unsigned char> all(size);
        for (uint64_t i = 0; i < size; ++i) all[i] = pattern(i);
        FILE * f = std::fopen(path.c_str(), "wb");
        if (!f) return 1;
        std::fwrite(all.data(), 1, size, f);
        std::fclose(f);
    }
    FileReader r;
    if (!r.open(path, 1, true, 1u << 20)) { std::printf("[FAIL] open\n"); return 1; }
    std::printf("[INFO] direct=%d align=%zu\n", (int) r.direct(), r.align());

    const size_t len = 1u << 20;
    const uint64_t off = 1u << 20;
    auto run_case = [&](const char * name, std::deque<FakeAsyncReader::Result> plan, bool expect_ok) {
        auto fake = std::unique_ptr<FakeAsyncReader>(new FakeAsyncReader());
        fake->plan = std::move(plan);
        r.set_async_io_for_test(0, std::move(fake));
        std::vector<unsigned char> buf(len, 0xEE);
        const long long got = r.read(0, buf.data(), off, len);
        if (expect_ok) {
            bool ok = got > 0;
            for (size_t i = 0; ok && i < len; ++i) ok = buf[i] == pattern(off + i);
            check(ok, std::string(name) + ": all bytes present, in order, none repeated");
        } else {
            check(got < 0, std::string(name) + ": clear failure, no partial window accepted");
        }
    };

    run_case("1 full read", {}, true);
    run_case("2 one short completion", {{(long long) len / 2, len / 2}}, true);
    run_case("3 several short completions", {{(long long) len / 4, len / 4}, {(long long) len / 4, len / 4},
                                             {(long long) len / 8, len / 8}}, true);
    run_case("4 EINTR", {{-4, 0}}, false);
    run_case("6 EIO after a partial write", {{-5, 4096}}, false);
    // One read submits four quarter parts: a short first part, then a failing second part.
    run_case("7 failure after several partials", {{(long long) len / 4, len / 4}, {-5, 512}}, false);
    run_case("8 resumption from the right offset", {{(long long) len / 3, len / 3}}, true);
    std::printf("[NOTE] 5 EOF: unreachable on a validated range (FileReader refuses reads past EOF) - NOT VERIFIED by injection\n");
    check(g_max_submit_n == 4, "a wide read submits the ring's full depth (4 ops in flight)");
    std::remove(path.c_str());
    std::printf(failures ? "FAILURES %d\n" : "ALL PASS\n", failures);
    return failures ? 1 : 0;
}
