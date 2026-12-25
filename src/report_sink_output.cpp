#include "report_sink_output.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <system_error>
#if defined(__linux__)
#include <pineforge/detail/scratch_directory.hpp>
#include <sys/vfs.h>
#endif
#include <unistd.h>

namespace pineforge {
namespace report_sink {
namespace {

// Direct I/O takes aligned memory only.
char* window_in(char* storage) {
    const auto address = reinterpret_cast<std::uintptr_t>(storage);
    return reinterpret_cast<char*>((address + io_alignment - 1) & ~(io_alignment - 1));
}

} // namespace

Output::Output(const char* name)
    : path(name, ::strnlen(name, CacheDefaults::TextWindows::path_bytes)),
      buffer(window_in(storage.data())) {}

Output::Output(int stream)
    : descriptor(stream), borrowed(true), buffer(window_in(storage.data())) {}

Output::~Output() {
    // Resource release only: abandoned buffered bytes never cause a
    // successful trailer or an unchecked destructor-time write.
    if (!borrowed && descriptor >= 0) { counted.reset(); ::close(descriptor); }
}

void Output::require_writing() const {
    if (phase != Phase::writing)
        throw WriterError(WriterFailure::invalid_state, "report sink is not accepting records");
}

void Output::fail() noexcept {
    if (phase != Phase::complete) { phase = Phase::failed; used = 0; }
}

void Output::io_error(const char* operation, int number) {
    fail();
    throw WriterError(WriterFailure::io, std::string("report sink ") + operation + ": "
                      + std::error_code(number, std::generic_category()).message(), number);
}

void Output::create(mode_t mode, const char* failure) {
    int opened;
    do { opened = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode); }
    while (opened < 0 && errno == EINTR);
    if (opened < 0) io_error(failure, errno);
    descriptor = opened;
    uncached();
}

void Output::validate_stream() {
    struct stat info{};
    int result;
    do { result = ::fstat(descriptor, &info); } while (result < 0 && errno == EINTR);
    if (result < 0) io_error("fstat failed", errno);
    socket = S_ISSOCK(info.st_mode);
    if (!socket && !S_ISFIFO(info.st_mode))
        io_error("fd is not a FIFO or stream socket", EINVAL);
    if (socket) {
        int type = 0;
        socklen_t length = sizeof type;
        do { result = ::getsockopt(descriptor, SOL_SOCKET, SO_TYPE, &type, &length); }
        while (result < 0 && errno == EINTR);
        if (result < 0) io_error("getsockopt failed", errno);
        if (type != SOCK_STREAM) io_error("fd is not a stream socket", EINVAL);
    }
}

void Output::wait_writable() {
    pollfd ready{descriptor, POLLOUT, 0};
    int result;
    do { result = ::poll(&ready, 1, -1); } while (result < 0 && errno == EINTR);
    if (result < 0) io_error("poll failed", errno);
    if (ready.revents & POLLNVAL) io_error("poll invalid fd", EBADF);
    if (ready.revents & (POLLERR | POLLHUP)) io_error("stream peer closed", EPIPE);
}

// A file that no name leads to is gone with the program that holds it open. Nobody can miss
// it after that, so it goes through the page cache and no write waits for the disk.
void Output::uncached() {
    struct stat info{};
    if (::fstat(descriptor, &info) != 0) io_error("stat failed", errno);
    if (!S_ISREG(info.st_mode)) io_error("requires a disk-backed regular file", EINVAL);
    nameless = info.st_nlink == 0;
#if defined(__linux__)
    struct statfs filesystem{};
    if (::fstatfs(descriptor, &filesystem) != 0) io_error("filesystem query failed", errno);
    if (detail::scratch_filesystem_is_memory(filesystem.f_type)) {
        // Its pages are the file itself: there is no cache to go around.
        if (detail::work_files_in_memory()) return;
        io_error("requires disk backing, not tmpfs or ramfs", EINVAL);
    }
    if (nameless) return;
    const int flags = ::fcntl(descriptor, F_GETFL);
    if (flags < 0 || ::fcntl(descriptor, F_SETFL, flags | O_DIRECT) < 0)
        io_error("uncached I/O setup failed", errno);
#elif defined(__APPLE__)
    if (nameless) return;
    if (::fcntl(descriptor, F_NOCACHE, 1) < 0) io_error("uncached I/O setup failed", errno);
#else
    if (nameless) return;
    io_error("uncached I/O is unavailable", ENOTSUP);
#endif
}

void Output::put(std::string_view bytes, bool hashed) {
    while (!bytes.empty()) {
        const auto take = std::min(io_window - used, bytes.size());
        std::memcpy(buffer + used, bytes.data(), take);
        used += take;
        bytes.remove_prefix(take);
        if (used == io_window) {
            // Hash each window once, just before losing its bytes. A
            // trailer can fill a window whose prefix was already hashed.
            if (hashed) hash.update({buffer, used});
            flush();
        }
    }
}

void Output::flush() {
    if (!used) return;
    // Only direct I/O asks for whole blocks.
    const auto aligned = nameless ? used : (used + io_alignment - 1) & ~(io_alignment - 1);
    std::memset(buffer + used, 0, aligned - used);
    std::size_t written = 0;
    const auto extent = borrowed ? used : admit(aligned);
    while (written < extent) {
        const auto count = borrowed
            ? (socket
                ? ::send(descriptor, buffer + written, extent - written, MSG_NOSIGNAL)
                : ::write(descriptor, buffer + written, extent - written))
            : ::pwrite(descriptor, buffer + written, extent - written, offset + written);
        if (count < 0) {
            const int number = errno;
            if (number == EINTR) continue;
            if (number == EAGAIN || number == EWOULDBLOCK) {
                wait_writable();
                continue;
            }
            io_error("write failed", number);
        }
        if (count == 0) io_error("write made no progress", EIO);
        written += static_cast<std::size_t>(count);
    }
    if (borrowed) {
        used = 0;
        return;
    }
    if (!nameless) {
        if (::ftruncate(descriptor, offset + used) != 0) io_error("truncate failed", errno);
        // Direct I/O bypasses data cache; a returned pwrite has released the
        // window, so reuse needs no sync. No buffered fallback or eviction.
        unsynced = true;
    }
    if (used == io_window) { offset += used; used = 0; }
    // Keep a partial window for an aligned rewrite on the next append;
    // padding never appears inside the logical stream.
}

// One fdatasync (fsync on other systems) makes every written window and the size
// of a file with a name durable; write_trailer and abandon call it before they return.
void Output::synchronize() {
    if (!unsynced) return;
    int status;
#if defined(__linux__)
    do { status = ::fdatasync(descriptor); } while (status < 0 && errno == EINTR);
#else
    do { status = ::fsync(descriptor); } while (status < 0 && errno == EINTR);
#endif
    if (status < 0) io_error("synchronize failed", errno);
    unsynced = false;
}

void Output::cut(off_t length) noexcept {
    // What failed may not have come this far: never fill a file up with zeros.
    struct stat info{};
    if (::fstat(descriptor, &info) != 0 || info.st_size <= length) return;
    int status;
    do { status = ::ftruncate(descriptor, length); } while (status < 0 && errno == EINTR);
}

void Output::abandon() {
    try {
        require_writing();
        // put() can cross the fixed buffer boundary. Flush its retained
        // suffix here so EOF follows a whole record, never a part of one.
        flush();
        synchronize();
        fail();
    } catch (...) {
        fail();
        throw;
    }
}

void Output::release() noexcept {
    fail();
    if (!borrowed && descriptor >= 0) {
        counted.reset();
        ::close(std::exchange(descriptor, -1));
    }
}

// The file counts with the other work files of the run. A stream never comes here.
// One window is always smaller than what may go in one piece.
std::size_t Output::admit(std::size_t bytes) {
    // The pages of a file without a name wait in memory for the disk.
    if (nameless) {
        if (const int error = detail::pages_written(descriptor, bytes)) io_error("write failed", error);
    }
    if (!counted) {
        auto files = detail::ScratchFile::work_files();
        if (!files) return bytes;
        counted = std::make_unique<detail::WorkFiles::File>(std::move(files));
        counted->opened(descriptor);
    }
    try {
        return counted->admit(static_cast<std::uint64_t>(offset), bytes, detail::QuotaArtifact::sink);
    } catch (const coded<std::runtime_error>& error) {
        // Every caller handles the writer's own error type. Keep the code and its values.
        WriterError refused(WriterFailure::io, error.what());
        static_cast<RunFailureInfo&>(refused) = error;
        throw refused;
    }
}

} // namespace report_sink
} // namespace pineforge
