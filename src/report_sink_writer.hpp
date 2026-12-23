#pragma once

#include <pineforge/report_sink_writer.hpp>
#include <pineforge/cache_policy.hpp>
#include <pineforge/run_failure.hpp>

#include <cerrno>
#include <stdexcept>
#include <string>
#include <utility>

namespace pineforge {
namespace report_sink {

// The most that one writer holds: a full line, or the rows and texts of the
// blocks that are still open, then its transfer window and its counters.
inline constexpr std::size_t kWriterBytes =
    CacheDefaults::TextWindows::run_name_bytes + 2 * 64 * 1024;

// Carry the validated cause from the syscall to every run-boundary wrapper.
// Only errno distinguishes a closed peer; human operation text is diagnostic.
enum class WriterFailure { io, invalid_input, invalid_state };

class WriterError final : public std::runtime_error, public RunFailureInfo {
public:
    WriterError(WriterFailure reason, std::string message, int error_number = 0)
        : std::runtime_error(std::move(message)),
          RunFailureInfo(reason == WriterFailure::io ? RunFailureCode::report_sink_failed
                                                     : RunFailureCode::engine_invariant,
              reason == WriterFailure::io
                  ? RunFailureArgs{{"reason", error_number == EPIPE || error_number == ECONNRESET
                                                 ? "sink_peer_closed" : "sink_io"}}
                  : RunFailureArgs{}),
          reason_(reason), error_number_(error_number) {}

    WriterFailure reason() const noexcept { return reason_; }
    int error_number() const noexcept { return error_number_; }

private:
    WriterFailure reason_;
    int error_number_;
};

// pf_report_rows_take_v1 behind its check of the structure.
int take_rows(pf_report_rows_v1& piece) noexcept;

} // namespace report_sink
} // namespace pineforge
