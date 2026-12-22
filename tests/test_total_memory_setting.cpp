// SPDX-License-Identifier: Apache-2.0
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/detail/scratch_file.hpp>

#include <algorithm>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr std::uint32_t total_kind = 32;
#ifdef PF_CACHE_KIND_TOTAL_MEMORY
static_assert(PF_CACHE_KIND_TOTAL_MEMORY == total_kind);
#endif

void require(bool ok, const std::string& why) {
    if (!ok) throw std::runtime_error(why);
}

class Example final : public source::PineStrategyHost {
public:
    Example() {
        source::PineStrategyConfig config;
        config.initial_capital = 1000000;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1;
        configure_pine_strategy(config);
        set_trace_enabled(true);
        set_broker_state_hash_recording(true);
    }
    pf_strategy_t handle() { return static_cast<BacktestEngine*>(this); }
    int set(std::uint64_t bytes, bool override_trade = false) {
        const pf_cache_policy_entry_v1 entries[] = {
            {total_kind, 0, bytes}, {PF_CACHE_KIND_TRADE_PAGES, 0, 8192}};
        const pf_cache_policy_v1 policy{sizeof(policy), 1, override_trade ? 2u : 1u, entries, {}};
        return strategy_set_cache_policy_v1(handle(), &policy);
    }
    void on_source_bar(const Bar& bar) override {
        run_store = detail::ScratchRun::current();
        strategy_entry(bar_index_ % 2 ? "right" : "left", bar_index_ % 2 == 0);
        trace("value", bar.close);
        if (trades_.size() > TradeLedger::kResidentRows) {
            trace("earliest", trades_.read(0).pnl);
            const auto held = trades_.cache_resident_bytes();
            const auto fixed = TradeLedger::resident_cache_bytes(0);
            if (held > fixed) ledger_peak = std::max(ledger_peak, held - fixed);
        }
    }
    std::size_t ledger_peak = 0;
    std::shared_ptr<detail::ScratchRun> run_store;
};

class Result {
public:
    ReportC report{};
    Result(Example& engine, const std::vector<Bar>& bars) {
        engine.run(bars.data(), static_cast<int>(bars.size()));
        require(!engine.last_run_status() && engine.last_error().empty(),
                "NOT COMPARED run status=" + std::to_string(engine.last_run_status()) +
                "/0 error='" + engine.last_error() + "'/''");
        engine.fill_report(&report);
        require(!engine.last_run_status() && engine.last_error().empty(),
                "NOT COMPARED report status=" + std::to_string(engine.last_run_status()) +
                "/0 error='" + engine.last_error() + "'/''");
    }
    ~Result() { BacktestEngine::free_report(&report); }
    Result(const Result&) = delete;
};

// Compare floating point fields as bytes (including NaNs), never structure
// padding, pointer addresses or the filename of a mapped array.
void compare(const ReportC& a, const ReportC& b, std::int64_t bars) {
    const auto aligned = [](const auto* x, const auto* y, std::int64_t n, std::int64_t m,
                            const char* name) {
        require(n == m && n >= 0 && (!n || (x && y)),
                std::string("NOT COMPARED ") + name + "=" + std::to_string(n) + "/" +
                std::to_string(m) + " present=" + std::to_string(x != nullptr) + "/" +
                std::to_string(y != nullptr));
    };
    aligned(a.trades, b.trades, a.trades_len, b.trades_len, "trades");
    aligned(a.trace, b.trace, a.trace_len, b.trace_len, "trace");
    aligned(a.trace_names, b.trace_names, a.trace_names_len, b.trace_names_len, "names");
    aligned(a.security_diag, b.security_diag, a.security_diag_len, b.security_diag_len, "diagnostics");
    aligned(a.equity_curve, b.equity_curve, a.equity_curve_len, b.equity_curve_len, "equity");
    require(a.broker_state_hash_len == bars && b.broker_state_hash_len == bars
            && a.broker_state_hash && b.broker_state_hash,
            "NOT COMPARED hashes=" + std::to_string(a.broker_state_hash_len) + "/" +
            std::to_string(b.broker_state_hash_len) + " expected " + std::to_string(bars));
#define SAME(field) require(std::memcmp(&a.field, &b.field, sizeof(a.field)) == 0, #field)
    SAME(total_trades); SAME(net_profit);
    SAME(input_bars_processed); SAME(script_bars_processed);
    SAME(security_feeds_total); SAME(security_eval_complete_total); SAME(security_eval_partial_total);
    SAME(magnifier_sub_bars_total); SAME(magnifier_sample_ticks_total);
    SAME(input_tf_seconds); SAME(script_tf_seconds); SAME(script_tf_ratio);
    SAME(needs_aggregation); SAME(bar_magnifier_enabled); SAME(metrics);
    require(a.trades_len > static_cast<int>(TradeLedger::kResidentRows) && a.equity_curve_len > 0
            && a.trace_len > 0 && a.trace_names_len > 0,
            "NOT COMPARED expected archived trades and nonempty arrays; trades=" +
            std::to_string(a.trades_len) + " curve=" + std::to_string(a.equity_curve_len) +
            " trace=" + std::to_string(a.trace_len) + " names=" + std::to_string(a.trace_names_len));
    for (std::int64_t i = 0; i < bars; ++i) SAME(broker_state_hash[i]);
    for (std::int64_t i = 0; i < a.equity_curve_len; ++i) SAME(equity_curve[i]);
    for (int i = 0; i < a.trace_len; ++i) SAME(trace[i]);
    for (int i = 0; i < a.trace_names_len; ++i)
        require(std::strcmp(a.trace_names[i], b.trace_names[i]) == 0, "trace name");
    for (int i = 0; i < a.security_diag_len; ++i) {
        SAME(security_diag[i].sec_id); SAME(security_diag[i].feed_count);
        SAME(security_diag[i].eval_complete_count); SAME(security_diag[i].eval_partial_count);
    }
    for (int i = 0; i < a.trades_len; ++i) {
        SAME(trades[i].entry_time); SAME(trades[i].exit_time);
        SAME(trades[i].entry_price); SAME(trades[i].exit_price);
        SAME(trades[i].pnl); SAME(trades[i].pnl_pct); SAME(trades[i].is_long);
        SAME(trades[i].max_runup); SAME(trades[i].max_drawdown);
        SAME(trades[i].qty); SAME(trades[i].commission);
        SAME(trades[i].entry_bar_index); SAME(trades[i].exit_bar_index);
        SAME(trades[i].open_at_end); SAME(trades[i].entry_commission);
    }
#undef SAME
}
} // namespace

int main() try {
    Example small;
    if (small.set(1024 * 1024) != 0)
        throw std::runtime_error(std::string("kind 32 rejected: ") +
                                 strategy_get_last_error_args(small.handle()));
    const auto minimum = [&] {
        const std::string prefix = "{\"input\":\"cache_policy\",\"minimum_bytes\":\"";
        const std::string args = strategy_get_last_error_args(small.handle());
        require(std::string(strategy_get_last_error_code(small.handle())) == "setting_rejected"
                && args.find(prefix) == 0 && args.find("\"reason\":\"value_below_minimum\"") !=
                    std::string::npos, "unexpected refusal: " + args);
        return std::stoull(args.substr(prefix.size()));
    };
    require(small.set(0) == -1, "zero total accepted");
    const auto floor = minimum();
    require(floor && small.set(floor - 1) == -1 && minimum() == floor, "incorrect minimum");
    require(small.set(floor) == 0, "advertised minimum rejected");
    require(small.set(floor, true) == -1 && minimum() == floor + 8192, "override not deducted");
    require(small.set(floor + 8192, true) == 0 &&
            small.cache_policy_config().trade_pages.capacity_bytes == 8192, "override resized");
    require(small.set(std::numeric_limits<std::size_t>::max()) == 0 &&
            small.cache_policy_config().order_cache_bytes > CacheDefaults::default_order_pool_bytes,
            "large total did not expand order storage");
    const auto total = 2 * floor;
    require(small.set(total) == 0, "small total rejected");
    std::vector<Bar> bars;
    for (int i = 0; i < 384; ++i) {
        const auto p = 80.0 + (i % 17) * 0.25;
        bars.push_back({p, p + 1, p - 1, p + 0.125, 10, 1704067200000LL + i * 60000LL});
    }
    Result limited(small, bars);
#ifdef PF_CACHE_KIND_TOTAL_MEMORY
    require(small.run_store && small.run_store->memory(), "NOT COMPARED missing run counters");
    const auto& memory = *small.run_store->memory();
    std::cout << "peak=" << memory.peak() << " total=" << total
              << " written=" << memory.written() << " read=" << memory.read() << '\n';
    require(memory.written() > 0, "NOT COMPARED written=0 expected >0");
    require(memory.peak(detail::Store::pages) > 0, "NOT COMPARED shared pages=0 expected >0");
    require(small.ledger_peak > 0 && small.ledger_peak <= memory.peak(detail::Store::ledger),
            "NOT COMPARED ledger=" + std::to_string(small.ledger_peak) +
            " accounted=" + std::to_string(memory.peak(detail::Store::ledger)));
    const auto rows = memory.peak(detail::Store::rows);
    require(rows > 0 && rows < bars.size() * sizeof(pf_equity_point_t),
            "NOT COMPARED recorded rows=" + std::to_string(rows));
    require(memory.peak() > 0 && memory.peak() <= total, "invalid peak");
#else
    throw std::runtime_error("NOT COMPARED missing store accounting");
#endif
    Example normal;
    Result reference(normal, bars);
    compare(reference.report, limited.report, bars.size());
    return 0;
} catch (const std::exception& error) {
    std::cerr << "FAIL " << error.what() << '\n';
    return 1;
}
