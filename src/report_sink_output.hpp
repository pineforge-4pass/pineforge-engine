#pragma once

#include "report_sink_writer.hpp"
#include "sha256.hpp"

#include <pineforge/detail/scratch_file.hpp>

#include <array>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <sys/types.h>

namespace pineforge {
namespace report_sink {

inline constexpr std::size_t io_window = 64 * 1024;
inline constexpr std::size_t io_alignment = 4096;

// The way from a writer to its file or stream: one window, the SHA-256 of what
// left it, and the state that decides whether more may follow.
struct Output {
    enum class Phase { configured, writing, complete, failed };
    std::string path;
    int descriptor = -1;
    std::unique_ptr<detail::WorkFiles::File> counted; // our own file, where the run has a limit
    bool borrowed = false, socket = false;
    Phase phase = Phase::configured;
    Sha256 hash;
    std::array<char, io_window + io_alignment - 1> storage{};
    char* buffer;
    std::size_t used = 0;
    off_t offset = 0;
    bool unsynced = false;
    bool nameless = false; // our file, but no name leads to it any more

    explicit Output(const char* name); // a file of our own, made later by create()
    explicit Output(int stream);       // a stream that stays the caller's
    ~Output();
    Output(const Output&) = delete;
    Output& operator=(const Output&) = delete;

    void require_writing() const;
    void fail() noexcept;
    [[noreturn]] void io_error(const char* operation, int number);
    void create(mode_t mode, const char* failure);
    void validate_stream();
    void put(std::string_view bytes, bool hashed = true);
    void flush();
    void synchronize();
    // Back to a length that the file had before, after a failure behind it.
    void cut(off_t length) noexcept;
    void abandon();
    void release() noexcept;

private:
    void uncached();
    void wait_writable();
    std::size_t admit(std::size_t bytes);
};

} // namespace report_sink
} // namespace pineforge
