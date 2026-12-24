// SPDX-License-Identifier: Apache-2.0
// A report file without a name is gone with the program that holds it open, so a run doesn't
// wait until its rows have reached the disk. A file with a name still does. Both get the same
// bytes, with the stores of a usual run and with the smallest ones.
#include "work_file_limit_fixture.hpp"

#include <cstddef>
#include <exception>
#include <fcntl.h>
#include <iostream>
#include <string>
#include <string_view>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

namespace {
struct Waits {
    unsigned long writes = 0, syncs = 0; // writes past the page cache, and waits for all of a file
} waits;
bool counting = false;
} // namespace

// The engine is linked into this program, so its calls come here.
extern "C" ssize_t pwrite(int fd, const void* data, std::size_t size, off_t at) {
    if (counting && (::fcntl(fd, F_GETFL) & O_DIRECT)) ++waits.writes;
    return ::syscall(SYS_pwrite64, fd, data, size, at);
}
extern "C" int fdatasync(int fd) {
    waits.syncs += counting;
    return static_cast<int>(::syscall(SYS_fdatasync, fd));
}

namespace {
using namespace work_file_test;

std::string text_of(int fd) {
    std::string text;
    char piece[65536];
    for (ssize_t size; (size = ::pread(fd, piece, sizeof piece, static_cast<off_t>(text.size()))) != 0;) {
        require(size > 0, "NOT COMPARED: the report file can't be read");
        text.append(piece, static_cast<std::size_t>(size));
    }
    return text;
}

// One run whose rows go to the file at `path`, and what it waited for.
Waits run_into(const std::string& path, const Folder& folder, bool smallest, const char* name) {
    constexpr int trades = 20000;
    const auto bars = bars_for(trades);
    Turning host;
    if (smallest) take_smallest_stores(host, bars.size());
    cr150_w1::install_path(host, path, folder.path);
    pineforge::ReportC report{};
    waits = {};
    counting = true;
    cr150_w1::run(host, bars);
    if (host.last_run_status() == 0) host.fill_report(&report);
    counting = false;
    const auto total = report.total_trades;
    pineforge::BacktestEngine::free_report(&report);
    require(host.last_run_status() == 0 && total == trades + 1,
            "NOT COMPARED: " + std::to_string(total) + " trades in the report: " + host.last_error());
    std::cout << (smallest ? "smallest" : "default") << " stores, a file " << name << ": " << waits.writes
              << " writes past the page cache, " << waits.syncs << " syncs\n";
    return waits;
}

void compare(const Folder& folder, bool smallest) {
    const auto named = run_into(folder.sink(), folder, smallest, "with a name");
    const int written = ::open(folder.sink().c_str(), O_RDONLY | O_CLOEXEC);
    require(written >= 0, "NOT COMPARED: no report file");
    const auto expected = text_of(written);
    ::close(written);

    const auto path = folder.path + "/nameless";
    const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    require(fd >= 0 && ::unlink(path.c_str()) == 0, "NOT COMPARED: no file for the rows");
    const auto nameless = run_into("/dev/fd/" + std::to_string(fd), folder, smallest, "without a name");
    const auto text = text_of(fd);
    ::close(fd);

    require(named.writes > 1 && named.syncs == 1, "NOT COMPARED: a file with a name has another way to the disk");
    require(expected.size() > 1024 * 1024, "NOT COMPARED: the file is too small");
    require(text == expected, "a file without a name gets other rows");
    require(nameless.writes == 0 && nameless.syncs == 0, "the run waits for the disk, and nobody can miss the file");
}
} // namespace

int main() {
    try {
        const Folder folder;
        compare(folder, false);
        compare(folder, true);
        return 0;
    } catch (const std::exception& error) {
        const std::string_view text = error.what();
        std::cerr << (text.find("NOT COMPARED") == 0 ? "" : "FAIL: ") << text << '\n';
        return 1;
    }
}
