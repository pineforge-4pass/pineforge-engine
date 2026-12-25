// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <pineforge/detail/waiting_pages.hpp>

#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace pineforge::runner {

// Bars from a pipe can be read only once, and a run that counts its bars before it loads them reads
// them twice. So they go into a file first, and both times the run reads that. The file has no name:
// the disk has its room back when this object goes, and when the program ends, however it does.
class StoredPipe {
public:
    StoredPipe() = default;
    StoredPipe(const StoredPipe&) = delete;
    StoredPipe& operator=(const StoredPipe&) = delete;
    ~StoredPipe() { close(); }

    // Makes the file in this folder. False where there can be none that this program can open again.
    bool open_in(const std::string& folder) {
        auto name = folder + "/pineforge-pipe-XXXXXX";
        file_ = ::mkstemp(name.data());
        if (file_ < 0) return false;
        // Where the caller limits the size of files, a write fails then as on a full disk.
        std::signal(SIGXFSZ, SIG_IGN);
        const bool alone = !::unlink(name.c_str()) && !::fcntl(file_, F_SETFD, FD_CLOEXEC);
        const int again = ::open(path().c_str(), O_RDONLY | O_CLOEXEC);
        struct stat ours{}, found{};
        const bool same = alone && again >= 0 && !::fstat(file_, &ours) && !::fstat(again, &found) &&
                          ours.st_dev == found.st_dev && ours.st_ino == found.st_ino;
        if (again >= 0) ::close(again);
        if (!same) close();
        return same;
    }
    // Adds these bytes. Answers with 0, or with the system's number for what went wrong.
    int write(std::string_view bytes) {
        while (!bytes.empty()) {
            const auto written = ::write(file_, bytes.data(), bytes.size());
            if (written < 0 && errno == EINTR) continue;
            if (written <= 0) return written ? errno : EIO;
            const auto size = static_cast<std::size_t>(written);
            if (const int lost = pineforge::detail::pages_written(file_, size)) return lost;
            bytes.remove_prefix(size);
        }
        return 0;
    }
    // Whoever opens this path in this program reads the file from its start.
    std::string path() const { return "/proc/self/fd/" + std::to_string(file_); }
    void close() {
        if (file_ >= 0) ::close(std::exchange(file_, -1));
    }

private:
    int file_ = -1;
};

} // namespace pineforge::runner
