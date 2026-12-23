#pragma once

// Report-only provenance. Nothing here supplies an execution decision. The
// optional owner shares ReportSinkState's output/hash waiver and copy policy.
#include <pineforge/detail/scratch_sequence.hpp>
#include <pineforge/report_sink_writer.hpp>

#include <cstdint>
#include <memory>
#include <string>

namespace pineforge {
struct Trade;
namespace report {

enum class EquityBasis : std::uint8_t { kernel_open, range_end, terminal_quote, anchor };
// What a point adds its open part to: the net profit of the closed trades, what the losses
// hold of the open lots' fees, and the equity with both. The fees are zero where each lot
// carries its own.
struct ReplayBalance {
    double net = 0, fees = 0, equity = 0;
};
struct ReplayEquity {
    std::int64_t time = 0;
    std::uint64_t settlements = 0;
    ReplayBalance closed;
    double term = 0;
    EquityBasis basis = EquityBasis::kernel_open;
};

class ReportReplay {
public:
    ReportReplay(std::string path, std::string run_id);
    std::unique_ptr<ReportReplay> configuration_copy() const;
    void begin(const std::string& scratch_dir, double capital, double pointvalue,
               bool selected, std::int64_t start, std::int64_t end);
    void close(std::size_t global);
    void point(const pf_equity_point_t& value, const ReplayBalance& closed);
    void amend_point(std::int64_t time, EquityBasis basis, double term, const ReplayBalance& closed);
    void write_q(const pf_equity_point_t& point);
    void write_r(std::size_t global, bool terminal);
    void finish(double net, std::string_view base_sha256);
    void release() noexcept;
    bool complete() const noexcept { return complete_; }
    bool begun() const noexcept { return writer_ != nullptr; }
    double pointvalue() const noexcept { return pointvalue_; }
    const std::string& path() const noexcept { return config_->path; }
    const std::string& scratch_directory() const noexcept { return directory_; }
    std::uint64_t q_count() const noexcept { return q_count_; }
    std::uint64_t r_count() const noexcept { return r_count_; }

private:
    struct Config { std::string path, run_id; };
    explicit ReportReplay(std::shared_ptr<const Config> config) : config_(std::move(config)) {}
    std::shared_ptr<const Config> config_;
    std::string directory_;
    detail::ScratchSequence<ReplayEquity> points_;
    std::unique_ptr<report_sink::LineWriter> writer_;
    std::uint64_t settlements_ = 0, q_count_ = 0, r_count_ = 0;
    double capital_ = 0, pointvalue_ = 0;
    bool selected_ = false, last_selected_ = false, complete_ = false;
    std::int64_t start_ = 0, end_ = 0;
};

// Keys are addresses of the unchanged engine-owned report state. Only ON
// configurations occupy nodes; destruction and moves retire/rebind the key.
void initialize_replay_registry();
void set_replay_handle_limit(std::size_t limit);
std::size_t replay_handle_count();
ReportReplay* find_replay(const void* key) noexcept;
void erase_replay(const void* key) noexcept;
void install_replay(const void* key, std::unique_ptr<ReportReplay> replay);
void copy_replay(const void* from, const void* to);
void move_replay(const void* from, const void* to) noexcept;
} // namespace report
} // namespace pineforge
