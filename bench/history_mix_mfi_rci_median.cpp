// Linux LP64 memory-gate workload. The same source runs on the pre-spill parent.
#include <pineforge/series.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <sys/resource.h>
#include <sys/stat.h>
#include <type_traits>
#include <vector>

#ifdef PINEFORGE_READ_COUNTERS
#include "history_read_counters.hpp"
#endif

namespace {
using namespace pineforge;

// A scratch file can disappear from the directory before its first write.
// Keep every creation, even if the OS later reuses its descriptor or inode.
struct Scratch {
    std::uint64_t device, inode;
};
std::vector<Scratch> scratch;
bool inode_error = false;

int created(int fd) {
    if (fd < 0) return fd;
    const int saved = errno;
    struct stat info{};
    if (::fstat(fd, &info)) inode_error = true;
    else {
        scratch.push_back({info.st_dev, info.st_ino});
#ifdef PINEFORGE_READ_COUNTERS
        history_io::created(fd, scratch.size());
#endif
    }
    errno = saved;
    return fd;
}
} // namespace

extern "C" int __real_mkstemp(char*);
extern "C" int __real_mkstemp64(char*);
extern "C" int __wrap_mkstemp(char* name) { return created(__real_mkstemp(name)); }
extern "C" int __wrap_mkstemp64(char* name) { return created(__real_mkstemp64(name)); }

namespace {
// Only scalar representations and counted strings. In particular, preserve
// NaN payloads and signed zeros, and never emit structure padding or pointers.
class Binary {
    std::ofstream out_;
    template<class T> void field(const T& value) {
        static_assert(std::is_arithmetic_v<T> || std::is_enum_v<T>);
        out_.write(reinterpret_cast<const char*>(&value), sizeof value);
    }
    void field(const std::string& text) {
        field(static_cast<std::uint64_t>(text.size()));
        out_.write(text.data(), static_cast<std::streamsize>(text.size()));
    }
public:
    explicit Binary(const std::string& path) {
        out_.exceptions(std::ios::failbit | std::ios::badbit);
        out_.open(path, std::ios::binary);
    }
    template<class... Fields> void operator()(const Fields&... fields) {
        (field(fields), ...);
    }
    void finish() { out_.close(); }
};

std::vector<Bar> generate(int n) {
    std::vector<Bar> bars;
    bars.reserve(n);
    std::uint32_t seed = 0x61d97b35u;
    auto next = [&] { return seed = seed * 1664525u + 1013904223u; };
    int open = 1600;
    for (int i = 0; i < n; ++i) {
        // Units of 1/16: all integer decisions, including tied prices.
        const int close = 1280 + static_cast<int>(next() >> 22);
        const int high = std::max(open, close) + 1 + static_cast<int>(next() >> 27);
        const int low = std::min(open, close) - 1 - static_cast<int>(next() >> 27);
        const auto volume = 1u + (next() >> 16);
        bars.push_back({open / 16.0, high / 16.0, low / 16.0, close / 16.0,
                        static_cast<double>(volume), INT64_C(1704067200000) + INT64_C(60000) * i});
        open = close;
    }
    return bars;
}

void require_count(const char* what, std::int64_t got, std::int64_t expected) {
    if (got != expected)
        throw std::runtime_error(std::string(what) + " observed=" + std::to_string(got)
                                 + " expected=" + std::to_string(expected));
}

class History final : public source::PineStrategyHost {
    const int n_;
    Binary indicators_, orders_, fills_;
    std::optional<Series<double>> series_;
    std::optional<ta::MFI> mfi_;
    std::optional<ta::RCI> rci_;
    std::optional<ta::Median> median_;
    int rows_ = 0, entries_ = 0, executions_ = 0;

public:
    History(int n, const std::string& dir)
        : n_(n), indicators_(dir + "/indicators.bin"), orders_(dir + "/orders.bin"),
          fills_(dir + "/fills.bin") {
        configure_pine_strategy(source::PineStrategyConfig{});
        set_broker_state_hash_recording(true);
    }

    void prepare_script_run(const Bar*, int, bool) override {
        // Latch the admitted run's history policy, never a standalone default.
        series_.emplace(n_);
        mfi_.emplace(n_ - 1);
        rci_.emplace(n_ - 1);
        median_.emplace(n_ - 1);
#ifdef PINEFORGE_READ_COUNTERS
        history_io::bind(*series_, *mfi_, *rci_, *median_, trades_);
#endif
    }

    void on_source_bar(const Bar& bar) override {
        series_->push(bar.close);
        const double flow = mfi_->compute(bar.close, bar.volume);
        const double rank = rci_->compute(bar.close);
        const double middle = median_->compute(bar.close);
        indicators_(flow, rank, middle);
        if (rows_ % 128 == 0) {
            const bool buy = rows_ % 256 == 0;
            const std::string id = buy ? "long" : "short";
            strategy_entry(id, buy);
            orders_(rows_, bar.timestamp, id, buy);
            ++entries_;
        }
        ++rows_;
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& e,
                                 const NativeDecisionContext&) override {
        const auto& r = e.request();
        fills_(e.ordinal, r.label, r.comment, r.call_ordinal, e.interval_index(),
               e.interval_open_ms(), e.effective_time_ms(), e.provenance(), e.cursor.t,
               e.raw_price, e.resolved_price, e.current_ticket, e.first_trade_index,
               e.closed_trade_count, e.opened_lot_incarnation, e.closed_units,
               e.opened_units, e.filled_working, e.terminal, e.cycle_before, e.cycle_after);
        ++executions_;
    }

    void finish_history(const std::string& dir, const std::vector<Bar>& bars) {
        require_count("strategy bars", rows_, n_);
        require_count("entries", entries_, 1 + (n_ - 1) / 128);
        require_count("executions", executions_, 1 + (n_ - 2) / 128);
        require_count("series", series_->size(), n_);
        indicators_.finish();
        orders_.finish();
        fills_.finish();
#ifdef PINEFORGE_READ_COUNTERS
        const detail::read_counters::Scan scan("offsets");
#endif
        Binary offsets(dir + "/offsets.bin");
        for (int i = 0; i < n_; ++i) {
            const double value = (*series_)[i];
            const double expected = bars[n_ - 1 - i].close;
            if (value != expected)
                throw std::runtime_error("offset " + std::to_string(i) + " observed="
                    + std::to_string(value) + " expected=" + std::to_string(expected));
            offsets(value);
        }
        offsets.finish();
    }
};

void stats(Binary& out, const pf_trade_stats_t& t) {
    out(t.num_trades, t.num_wins, t.num_losses, t.num_even, t.percent_profitable,
        t.net_profit, t.net_profit_pct, t.gross_profit, t.gross_profit_pct, t.gross_loss,
        t.gross_loss_pct, t.profit_factor, t.avg_trade, t.avg_trade_pct, t.avg_win,
        t.avg_win_pct, t.avg_loss, t.avg_loss_pct, t.ratio_avg_win_avg_loss, t.largest_win,
        t.largest_win_pct, t.largest_loss, t.largest_loss_pct, t.commission_paid,
        t.expectancy, t.max_consecutive_wins, t.max_consecutive_losses, t.avg_bars_in_trade,
        t.avg_bars_in_wins, t.avg_bars_in_losses);
}

void write_report(History& host, int n, const std::string& dir) {
#ifdef PINEFORGE_READ_COUNTERS
    detail::read_counters::Scan scan("report");
#endif
    ReportC r{};
    struct Release {
        ReportC& value;
        ~Release() { BacktestEngine::free_report(&value); }
    } release{r};
    host.fill_report(&r);
    require_count("report input", r.input_bars_processed, n);
    require_count("report script", r.script_bars_processed, n);
    require_count("equity points", r.equity_curve_len, n);
    require_count("broker hashes", r.broker_state_hash_len, n);
    require_count("report trades", r.trades_len, host.report_trade_count());
    require_count("closed trades", host.closed_trade_count(), (n - 2) / 128);
    if (!r.equity_curve || !r.broker_state_hash || !r.trades || r.trades_len <= 0)
        throw std::runtime_error("report arrays observed=missing expected=equity,hashes,trades");

    Binary out(dir + "/report.bin");
    out(r.total_trades, r.trades_len, r.net_profit, r.input_bars_processed,
        r.script_bars_processed, r.security_feeds_total, r.security_eval_complete_total,
        r.security_eval_partial_total, r.magnifier_sub_bars_total, r.magnifier_sample_ticks_total,
        r.input_tf_seconds, r.script_tf_seconds, r.script_tf_ratio, r.needs_aggregation,
        r.bar_magnifier_enabled, r.security_diag_len, r.trace_len, r.trace_names_len,
        r.equity_curve_len, r.broker_state_hash_len);
    for (int i = 0; i < r.security_diag_len; ++i) {
        const auto& d = r.security_diag[i];
        out(d.sec_id, d.feed_count, d.eval_complete_count, d.eval_partial_count);
    }
    for (int i = 0; i < r.trace_len; ++i) {
        const auto& t = r.trace[i];
        out(t.timestamp, t.bar_index, t.name_id, t.value);
    }
    for (int i = 0; i < r.trace_names_len; ++i) out(std::string(r.trace_names[i]));
    stats(out, r.metrics.all);
    stats(out, r.metrics.longs);
    stats(out, r.metrics.shorts);
    const auto& e = r.metrics.equity;
    out(e.max_equity_drawdown, e.max_equity_drawdown_pct, e.max_equity_runup,
        e.max_equity_runup_pct, e.buy_hold_return, e.buy_hold_return_pct, e.sharpe_monthly,
        e.sortino_monthly, e.sharpe_bar, e.sortino_bar, e.cagr, e.calmar, e.recovery_factor,
        e.time_in_market_pct, e.open_pl);
    for (int i = 0; i < n; ++i) {
        const auto& point = r.equity_curve[i];
        out(point.time_ms, point.equity, point.open_profit);
    }
    out.finish();

#ifdef PINEFORGE_READ_COUNTERS
    scan.phase("trades");
#endif
    Binary trades(dir + "/trades.bin");
    for (int i = 0; i < r.trades_len; ++i) {
        const auto& t = r.trades[i];
        const auto row = host.get_report_trade(i);
        trades(t.entry_time, t.exit_time, t.entry_price, t.exit_price, t.pnl, t.pnl_pct,
               t.is_long, t.max_runup, t.max_drawdown, t.qty, t.commission, t.entry_bar_index,
               t.exit_bar_index, t.open_at_end, t.entry_commission, row.entry_id, row.exit_id,
               row.entry_comment, row.exit_comment, row.entry_incarnation, row.exit_from_bracket,
               row.close_cause, row.exit_intent, row.exit_commission, row.cumulative_pnl,
               row.closes_before_entry);
    }
    trades.finish();

#ifdef PINEFORGE_READ_COUNTERS
    scan.phase("digests");
#endif
    Binary hashes(dir + "/digests.bin");
    for (int i = 0; i < n; ++i) hashes(r.broker_state_hash[i]);
    hashes(host.broker_state_hash(), host.order_fill_digest());
    hashes.finish();
}
} // namespace

int main(int argc, char** argv) try {
    if (argc != 3 || !*argv[2])
        throw std::runtime_error("usage: history_mix_mfi_rci_median N OUTPUT_DIRECTORY");
    int n = 0;
    const char* end = argv[1] + std::strlen(argv[1]);
    const auto parsed = std::from_chars(argv[1], end, n);
    if (parsed.ec != std::errc{} || parsed.ptr != end || n < 3)
        throw std::runtime_error(std::string("bars observed=") + argv[1] + " expected=integer>=3");
    const std::string dir = argv[2];
    if (::mkdir(dir.c_str(), 0755) && errno != EEXIST)
        throw std::runtime_error(dir + ": " + std::strerror(errno));

    const auto bars = generate(n);
#ifdef PINEFORGE_READ_COUNTERS
    history_io::Recording recording;
#endif
    using Clock = std::chrono::steady_clock;
    const auto start = Clock::now();
    {
        History host(n, dir);
        host.run(bars.data(), n);
        if (host.last_run_status() || !host.last_error().empty())
            throw std::runtime_error("run status=" + std::to_string(host.last_run_status())
                                     + " expected=0 " + host.last_error());
        host.finish_history(dir, bars);
        write_report(host, n, dir);
    }
    const std::chrono::duration<double> wall = Clock::now() - start;
    if (inode_error) throw std::runtime_error("scratch fstat failed; expected inode for every creation");
    struct rusage usage{};
    if (::getrusage(RUSAGE_SELF, &usage)) throw std::runtime_error("getrusage failed");
#ifdef PINEFORGE_READ_COUNTERS
    recording.write(dir, n);
#endif
    std::cout << std::setprecision(12) << "bars=" << n << " wall_s=" << wall.count()
              << " peak_rss_bytes=" << usage.ru_maxrss * 1024
              << " scratch_files=" << scratch.size() << " scratch_inodes=";
    if (scratch.empty()) std::cout << '-';
    for (std::size_t i = 0; i < scratch.size(); ++i)
        std::cout << (i ? "," : "") << scratch[i].device << ':' << scratch[i].inode;
    std::cout << '\n';
    return 0;
} catch (const std::exception& error) {
    std::cerr << "NOT COMPARED history_mix_mfi_rci_median: " << error.what() << '\n';
    return 1;
}
