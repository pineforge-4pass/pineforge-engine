// SPDX-License-Identifier: Apache-2.0
#include <pineforge/pineforge.h>
#include <pineforge/bar.hpp>
#include <pineforge/cache_policy.hpp>
#include <pineforge/order_money.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstring>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <type_traits>

namespace pineforge::order_machine::storage { class Pool; }

namespace {
using namespace pineforge;
namespace om = order_machine;

// A reader can wait until several settlements have passed. On the old
// account the exchange hands us the actual buffer retained between fills.
template<class Account, class Pool>
bool delayed_collection() {
    const om::Market market{1, 1};
    const om::Terms terms{100000, 1, 0, 0, om::Terms::PerUnit, 1};
    std::shared_ptr<Pool> output;
    constexpr bool has_sink = std::is_constructible_v<Account, om::Market, om::Terms,
                                                       std::shared_ptr<Pool>>;
    auto account = [&] {
        if constexpr (has_sink) {
            output = std::make_shared<Pool>(0);
            return Account(market, terms, output);
        } else return Account(market, terms);
    }();
    constexpr om::Ticket count = 1024;
    for (om::Ticket i = 1; i <= count; ++i) {
        account.booked({i, 1, 100, true, 2 * i, 1, {}}, 0);
        account.booked({i, 1, 103, false, 2 * i + 1, 1, {{i, 1}}}, 0);
    }
    const auto cuts = account.closed();
    if (cuts.size() != count || !account.state().lots.empty()) {
        std::cerr << "NOT COMPARED: cuts " << cuts.size() << '/' << count
                  << ", live lots " << account.state().lots.size() << "/0\n";
        return false;
    }
    for (om::Ticket i = 0; i < count; ++i) {
        const auto& cut = cuts[i];
        if (cut.lot != i + 1 || cut.steps != 1 || cut.entry != 100 || cut.exit != 103
            || cut.entry_fee != 1 || cut.exit_fee != 1 || cut.profit != 1) {
            std::cerr << "FAIL: unexpected cut at " << i << '\n';
            return false;
        }
    }
    auto resident = cuts.capacity() * sizeof(cuts.front());
    bool spilled = false;
    if constexpr (has_sink) {
        const auto usage = output->usage();
        resident = usage.resident_bytes;
        spilled = usage.spilled;
    }
    if (resident || !spilled || !account.closed().empty()) {
        std::cerr << "FAIL: settled bytes " << resident << "/0, spill " << spilled
                  << "/1; collection must drain every cut once\n";
        return false;
    }
    return true;
}

// Compare the bytes of values, including signed zero and NaN payloads.
// A string contributes its contents, never its allocator or address.
template<class T>
bool equal(const T& x, const T& y) {
    static_assert(std::is_trivially_copyable_v<T>);
    return std::memcmp(&x, &y, sizeof(T)) == 0;
}
bool equal(const std::string& x, const std::string& y) { return x == y; }

template<class T, class... Fields>
bool fields(const T& x, const T& y, Fields... members) {
    return (equal(x.*members, y.*members) && ...);
}

bool same_trade(const Trade& a, const Trade& b) {
    return fields(a, b, &Trade::entry_time, &Trade::exit_time, &Trade::entry_price,
        &Trade::exit_price, &Trade::qty, &Trade::pnl, &Trade::pnl_pct, &Trade::is_long,
        &Trade::entry_bar_index, &Trade::exit_bar_index, &Trade::entry_id, &Trade::entry_comment,
        &Trade::exit_comment, &Trade::exit_id, &Trade::exit_from_bracket, &Trade::max_runup,
        &Trade::max_drawdown, &Trade::commission, &Trade::entry_incarnation, &Trade::open_at_end,
        &Trade::close_cause, &Trade::sampled_max_runup_pct, &Trade::sampled_max_drawdown_pct,
        &Trade::exit_intent, &Trade::entry_commission, &Trade::exit_commission,
        &Trade::cumulative_pnl, &Trade::closes_before_entry);
}

template<class Policy>
auto bypass(Policy& policy, int) -> decltype(policy.materialized_cache_bytes = 0, void()) {
    policy.materialized_cache_bytes = 0;
}
// The previous ledger retains every requested row regardless of policy.
template<class Policy> void bypass(Policy&, long) {}

constexpr int count = 72;
struct Strategy final : source::PineStrategyHost {
    explicit Strategy(const CacheDefaults& policy) {
        source::PineStrategyConfig config;
        config.initial_capital = 100000;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1);
        set_broker_state_hash_recording(true);
        set_cache_policy(policy);
    }
    void on_source_bar(const Bar&) override {
        const auto missing = std::numeric_limits<double>::quiet_NaN();
        if (pine_bar_index() == 0) {
            for (int i = 0; i < count; ++i)
                strategy_order("opening " + std::to_string(i), true, 1, missing, missing, {}, 0,
                               std::string(1024, 'a' + i % 26));
        }
        if (pine_bar_index() == 1) strategy_close_all("settled");
    }
    const TradeLedger& ledger() const { return trades_; }
};

struct Report : ReportC {
    explicit Report(const Strategy& run) : ReportC{} { run.fill_report(this); }
    ~Report() { BacktestEngine::free_report(this); }
};

bool complete(const Report& r) {
    if (r.trades && r.trades_len == count && r.equity_curve && r.equity_curve_len > 0
        && r.broker_state_hash && r.broker_state_hash_len == 4 && !r.security_diag_len
        && !r.trace_len && !r.trace_names_len) return true;
    std::cerr << "NOT COMPARED: report rows " << r.trades_len << '/' << count
              << ", curve " << r.equity_curve_len << "/positive, hashes " << r.broker_state_hash_len
              << "/4, diagnostics " << r.security_diag_len << "/0, trace " << r.trace_len
              << "/0, names " << r.trace_names_len << "/0, present " << !!r.trades
              << !!r.equity_curve << !!r.broker_state_hash << "/111\n";
    return false;
}

bool same_report(const Report& a, const Report& b) {
    if (!complete(a) || !complete(b)) return false;
    if (a.equity_curve_len != b.equity_curve_len) {
        std::cerr << "NOT COMPARED: equity lengths " << a.equity_curve_len << '/'
                  << b.equity_curve_len << '\n';
        return false;
    }
    if (!fields(a, b, &ReportC::total_trades, &ReportC::net_profit, &ReportC::input_bars_processed,
                &ReportC::script_bars_processed, &ReportC::security_feeds_total,
                &ReportC::security_eval_complete_total, &ReportC::security_eval_partial_total,
                &ReportC::magnifier_sub_bars_total, &ReportC::magnifier_sample_ticks_total,
                &ReportC::input_tf_seconds, &ReportC::script_tf_seconds, &ReportC::script_tf_ratio,
                &ReportC::needs_aggregation, &ReportC::bar_magnifier_enabled, &ReportC::metrics)
        || std::memcmp(a.equity_curve, b.equity_curve, a.equity_curve_len * sizeof(*a.equity_curve))
        || std::memcmp(a.broker_state_hash, b.broker_state_hash, 4 * sizeof(*a.broker_state_hash))) {
        std::cerr << "FAIL: report totals, metrics, equity or hashes differ\n";
        return false;
    }
    for (int i = 0; i < count; ++i) {
        if (!fields(a.trades[i], b.trades[i], &TradeC::entry_time, &TradeC::exit_time,
                    &TradeC::entry_price, &TradeC::exit_price, &TradeC::pnl, &TradeC::pnl_pct,
                    &TradeC::is_long, &TradeC::max_runup, &TradeC::max_drawdown, &TradeC::qty,
                    &TradeC::commission, &TradeC::entry_bar_index, &TradeC::exit_bar_index,
                    &TradeC::open_at_end, &TradeC::entry_commission)) {
            std::cerr << "FAIL: report trade differs at " << i << '\n';
            return false;
        }
    }
    return true;
}

bool oldest_first() {
    // Two wide rows fit. Hitting the first must not save it from eviction.
    TradeLedger ledger(0);
    Trade row{};
    for (int i = 0; i < 3; ++i) {
        row.entry_comment.assign(24 * 1024, 'a' + i);
        ledger.push_back(row);
    }
    struct Read { int index; unsigned expected; };
    const Read pattern[] = {{0, 1}, {1, 1}, {0, 0}, {2, 1}, {1, 0}, {0, 1}};
    for (const auto [i, expected] : pattern) {
        const auto misses = ledger.read_cache_stats().cold_miss_count;
        const auto& text = ledger.materialize(i).entry_comment;
        const auto reads = ledger.read_cache_stats().cold_miss_count - misses;
        if (text != std::string(24 * 1024, 'a' + i) || reads != expected) {
            std::cerr << "FAIL: row " << i << " backing reads " << reads << '/' << expected << '\n';
            return false;
        }
    }
    return true;
}

bool independent_text(Strategy& run) {
    auto* handle = static_cast<BacktestEngine*>(&run);
    const char* first = strategy_closed_trade_entry_id(handle, 0);
    if (!first || !*first) {
        std::cerr << "NOT COMPARED: first entry id missing, expected opening 0\n";
        return false;
    }
    const std::string saved(first);
    for (int i = 0; i < count; ++i) {
        const char* comment = strategy_closed_trade_entry_comment(handle, i);
        const std::string copy = comment ? comment : "";
        if (copy.size() != 1024) {
            std::cerr << "NOT COMPARED: comment bytes " << copy.size()
                      << "/1024 at " << i << '\n';
            return false;
        }
        if (!strategy_closed_trade_exit_id(handle, i) || !strategy_closed_trade_exit_comment(handle, i)) {
            std::cerr << "NOT COMPARED: missing exit text at " << i << ", expected both fields\n";
            return false;
        }
    }
    if (saved != first) {
        std::cerr << "FAIL: reading other fields replaced the first entry id\n";
        return false;
    }
    const char* next = strategy_closed_trade_entry_id(handle, 1);
    if (!next || std::string(next) != "opening 1") {
        std::cerr << "FAIL: second entry id " << (next ? next : "missing") << "/opening 1\n";
        return false;
    }
    return true;
}

bool read_cache() {
    const Bar bars[] = {{100, 100, 100, 100, 1, 86400000}, {100, 101, 99, 100, 1, 86460000},
                        {104, 105, 103, 104, 1, 86520000}, {104, 104, 104, 104, 1, 86580000}};
    CacheDefaults policy;
    Strategy normal(policy);
    bypass(policy, 0);
    Strategy smallest(policy);
    for (auto* run : {&normal, &smallest}) {
        run->run(bars, 4, "1", "1");
        if (!run->last_error().empty() || run->trade_count() != count
            || run->report_trade_count() != count) {
            std::cerr << "NOT COMPARED: trades " << run->trade_count() << '/' << count
                      << ", report rows " << run->report_trade_count() << '/' << count
                      << ", error " << run->last_error() << "/empty\n";
            return false;
        }
    }
    const auto baseline = smallest.ledger().resident_size();
    for (int i = 0; i <= count; ++i) {
        const int index = i % count;
        if (!same_trade(normal.get_trade(index), smallest.get_trade(index))
            || !same_trade(normal.materialize_report_trade(index),
                           smallest.materialize_report_trade(index))) {
            std::cerr << "FAIL: closed trade differs at " << index << '\n';
            return false;
        }
    }
    if (!same_report(Report(normal), Report(smallest))) return false;
    const auto small = smallest.ledger().resident_size();
    const auto large = normal.ledger().resident_size();
    if (small > baseline + 1 || large <= small || large >= baseline + count) {
        std::cerr << "FAIL: resident rows with zero/default bytes " << small << '/' << large
                  << ", descriptor rows " << baseline << ", trades " << count << '\n';
        return false;
    }
    return oldest_first() && independent_text(smallest) && independent_text(normal);
}
} // namespace

int main() {
    const bool drained = delayed_collection<om::Account, om::storage::Pool>();
    const bool cached = read_cache();
    return drained && cached ? 0 : 1;
}
