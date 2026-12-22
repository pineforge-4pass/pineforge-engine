// SPDX-License-Identifier: Apache-2.0
// A limit on the work files adds no write and no truncate to a run, only looks at the size of
// the open files. Without a limit there are no such looks. The counts are printed: the same
// test built with an earlier engine shows that a run without a limit makes the same calls.
#include "work_file_limit_fixture.hpp"

#include <cstddef>
#include <exception>
#include <fcntl.h>
#include <iostream>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <unistd.h>

namespace {
struct Calls {
    unsigned long writes = 0, truncates = 0, looks = 0;
} calls;
bool counting = false;
} // namespace

// The engine is linked into this program, so its calls come here.
extern "C" ssize_t pwrite(int fd, const void* data, std::size_t size, off_t at) {
    calls.writes += counting;
    return ::syscall(SYS_pwrite64, fd, data, size, at);
}
extern "C" ssize_t pwritev(int fd, const iovec* data, int count, off_t at) {
    calls.writes += counting;
    return ::syscall(SYS_pwritev, fd, data, count, at, 0UL);
}
extern "C" ssize_t write(int fd, const void* data, std::size_t size) {
    calls.writes += counting;
    return ::syscall(SYS_write, fd, data, size);
}
extern "C" int ftruncate(int fd, off_t size) noexcept {
    calls.truncates += counting;
    return static_cast<int>(::syscall(SYS_ftruncate, fd, size));
}
extern "C" int fstat(int fd, struct stat* info) noexcept {
    calls.looks += counting;
    return ::fstatat(fd, "", info, AT_EMPTY_PATH);
}

namespace {
using namespace work_file_test;

// One run with a report sink, from its first bar to the end of its report.
Calls counted(const Folder& folder, bool smallest, const char* name, const char* limit) {
    constexpr int trades = 20000;
    const Environment variable(limit_variable, limit);
    const auto bars = bars_for(trades);
    Turning host;
    if (smallest) take_smallest_stores(host, bars.size());
    cr150_w1::install_path(host, folder.sink(), folder.path);
    pineforge::ReportC report{};
    calls = {};
    counting = true;
    cr150_w1::run(host, bars);
    if (host.last_run_status() == 0) host.fill_report(&report);
    counting = false;
    const auto total = report.total_trades;
    pineforge::BacktestEngine::free_report(&report);
    require(host.last_run_status() == 0 && total == trades + 1,
            "NOT COMPARED: " + std::to_string(total) + " trades in the report, "
                + std::to_string(trades + 1) + " expected: " + host.last_error());
    std::cout << (smallest ? "smallest" : "default") << " stores, limit " << name << ": writes "
              << calls.writes << ", truncates " << calls.truncates << ", fstat " << calls.looks << '\n';
    return calls;
}

struct Runs {
    Calls unset, empty, limited;

    Runs(const Folder& folder, bool smallest)
        : unset(counted(folder, smallest, "not set", nullptr)),
          empty(counted(folder, smallest, "empty", "")),
          limited(counted(folder, smallest, "out of reach", out_of_reach)) {}
    void compare() const {
        require(unset.writes && unset.truncates, "NOT COMPARED: the run wrote nothing");
        require(empty.writes == unset.writes && empty.truncates == unset.truncates
                    && empty.looks == unset.looks, "an empty limit changes the calls of a run");
        require(limited.writes == unset.writes && limited.truncates == unset.truncates,
                "a limit changes what a run writes");
        require(limited.looks > unset.looks, "a run with a limit never looks at its files");
    }
};
} // namespace

int main() {
    try {
        const Folder folder;
        // Every count is printed before the first check, so an earlier engine shows them all.
        const Runs smallest(folder, true), usual(folder, false);
        smallest.compare();
        usual.compare();
        return 0;
    } catch (const std::exception& error) {
        const std::string_view text = error.what();
        std::cerr << (text.find("NOT COMPARED") == 0 ? "" : "FAIL: ") << text << '\n';
        return 1;
    }
}
