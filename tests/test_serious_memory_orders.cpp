// SPDX-License-Identifier: Apache-2.0
#include "order_link_replay.hpp"
#include <pineforge/cache_policy.hpp>

#include <cstring>
#include <iostream>
#include <limits>
#include <string>
#include <type_traits>

namespace pineforge::order_machine::storage { struct SettlementUsage; }

namespace {
using namespace pineforge;

// Measure the original owning containers when building the test against
// the previous headers. A missing cache API alone is not the failure.
template<class Policy, class Usage, class = void>
struct Measure {
    struct Settlement {
        bool bounded(std::size_t, int) const { return true; }
    };
    static void configure(Policy&, std::size_t) {}
    template<class Desk> static void install(Desk&, const Policy&) {}
    template<class Desk>
    static bool check(const Desk& desk, std::size_t bytes, bool&) {
        const auto& state = desk.state();
        const auto names = state.seen.size() * sizeof(std::string);
        const auto book = state.book.size() * sizeof(order_machine::BookLot);
        if (names <= bytes && book <= bytes) return true;
        std::cerr << "resident name and book rows use " << names << '/' << book
                  << " bytes with allowance " << bytes << " each\n";
        return false;
    }
};

template<class Policy, class Usage>
struct Measure<Policy, Usage, std::void_t<decltype(Policy::order_cache_bytes)>> {
    struct Settlement : Usage {
        bool bounded(std::size_t bytes, int count) const {
            if (this->closes != static_cast<std::size_t>(count)) {
                std::cerr << "NOT COMPARED: expected " << count << " staged closes together, got "
                          << this->closes << '\n';
                return false;
            }
            if (this->selection_bytes == bytes && this->ledger_bytes <= bytes) return true;
            std::cerr << "settlement selection and ledger bytes " << this->selection_bytes
                      << '/' << this->ledger_bytes << " with budget " << bytes << '\n';
            return false;
        }
    };
    static void configure(Policy& policy, std::size_t bytes) {
        policy.order_cache_bytes = policy.name_cache_bytes = policy.match_cache_bytes = bytes;
        policy.output_cache_bytes = policy.lot_cache_bytes = bytes;
    }
    template<class Desk> static void install(Desk& desk, const Policy& policy) {
        desk.set_order_cache_policy(policy);
    }
    template<class Desk>
    static bool check(const Desk& desk, std::size_t bytes, bool& spilled) {
        const auto used = desk.order_cache_usage();
        for (const auto& pool : {used.orders, used.names, used.match, used.output}) {
            if (pool.resident_bytes > bytes) {
                std::cerr << "resident bytes " << pool.resident_bytes << " exceed " << bytes << '\n';
                return false;
            }
        }
        spilled |= used.orders.spilled && used.names.spilled && used.match.spilled && used.output.spilled;
        return true;
    }
};
using Measurement = Measure<CacheDefaults, order_machine::storage::SettlementUsage>;

// The same four bars admit a growing queue, attach one claim per lot,
// withdraw the claims and settle all the cuts at one price.
struct Strategy final : source::PineStrategyHost {
    int count;
    std::size_t bytes;
    int calls = 0;
    bool bounded = true;
    bool spilled = false;

    Strategy(int n, std::size_t allowance) : count(n), bytes(allowance) {
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000'000;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1);
        set_broker_state_hash_recording(true);
        CacheDefaults policy;
        Measurement::configure(policy, bytes);
        set_cache_policy(policy);
    }

    void on_source_bar(const Bar&) override {
        auto& desk = source::OrderLinkTest::active(link_).machine;
        const double missing = std::numeric_limits<double>::quiet_NaN();
        if (calls == 0) {
            Measurement::install(desk, cache_policy_for_run());
            for (int i = 0; i < count; ++i)
                link_.order("waiting " + std::to_string(i), true, 80, missing, 1, {}, {}, 0);
            link_.cancel_all();
            for (int i = 0; i < count; ++i) {
                auto id = "opening " + std::to_string(i);
                link_.order(id, true, missing, missing, 1, id, {}, 0);
            }
            link_.exit({"protection", {}, missing, missing, 120, 80, missing,
                        missing, missing, missing, missing, {}, "guard", {}, {}, {}});
        } else if (calls == 1) {
            execution::SelectedOpeningSet selection{position_cycle_seq_, {}};
            for (const auto& lot : pyramid_entries_)
                selection.incarnations.push_back(lot.entry_incarnation);
            const auto preview = inspect_native_settlement_selected(
                execution::Flatten{}, {100, "preview", {}}, selection);
            if (preview.status != execution::Status::Applied || preview.closed_units != count) {
                std::cerr << "NOT COMPARED: expected selection of " << count << " units, got "
                          << preview.closed_units << '\n';
                bounded = false;
            }
            link_.cancel("protection");
            link_.close_all("settled");
        }
        ++calls;
        bounded &= Measurement::check(desk, bytes, spilled);
    }
};

bool same(const Trade& a, const Trade& b) {
    return a.entry_id == b.entry_id && a.exit_id == b.exit_id
        && a.entry_comment == b.entry_comment && a.exit_comment == b.exit_comment
        && a.entry_time == b.entry_time && a.exit_time == b.exit_time
        && a.entry_bar_index == b.entry_bar_index && a.exit_bar_index == b.exit_bar_index
        && a.entry_price == b.entry_price && a.exit_price == b.exit_price
        && a.qty == b.qty && a.is_long == b.is_long && a.pnl == b.pnl && a.pnl_pct == b.pnl_pct
        && a.commission == b.commission && a.entry_commission == b.entry_commission
        && a.exit_commission == b.exit_commission && a.cumulative_pnl == b.cumulative_pnl
        && a.max_runup == b.max_runup && a.max_drawdown == b.max_drawdown
        && !std::memcmp(&a.sampled_max_runup, &b.sampled_max_runup, sizeof(double))
        && !std::memcmp(&a.sampled_max_drawdown, &b.sampled_max_drawdown, sizeof(double))
        && a.entry_incarnation == b.entry_incarnation && a.open_at_end == b.open_at_end
        && a.exit_from_bracket == b.exit_from_bracket && a.exit_intent == b.exit_intent
        && a.close_cause == b.close_cause && a.closes_before_entry == b.closes_before_entry;
}

struct Report : ReportC {
    explicit Report(const Strategy& run) : ReportC{} { run.fill_report(this); }
    ~Report() { BacktestEngine::free_report(this); }
};

bool same(const TradeC& a, const TradeC& b) {
    // Compare the field bytes, excluding alignment gaps between fields.
    const auto equal = [](const auto& lhs, const auto& rhs) {
        return !std::memcmp(&lhs, &rhs, sizeof(lhs));
    };
    return equal(a.entry_time, b.entry_time) && equal(a.exit_time, b.exit_time)
        && equal(a.entry_price, b.entry_price) && equal(a.exit_price, b.exit_price)
        && equal(a.pnl, b.pnl) && equal(a.pnl_pct, b.pnl_pct) && equal(a.is_long, b.is_long)
        && equal(a.max_runup, b.max_runup) && equal(a.max_drawdown, b.max_drawdown)
        && equal(a.qty, b.qty) && equal(a.commission, b.commission)
        && equal(a.entry_bar_index, b.entry_bar_index) && equal(a.exit_bar_index, b.exit_bar_index)
        && equal(a.open_at_end, b.open_at_end) && equal(a.entry_commission, b.entry_commission);
}

bool check(int count, std::size_t bytes) {
    const Bar bars[] = {{100, 100, 100, 100, 1, 86400000}, {100, 101, 99, 100, 1, 86460000},
                        {104, 105, 103, 104, 1, 86520000}, {104, 104, 104, 104, 1, 86580000}};
    Strategy large(count, 1024 * 1024), small(count, bytes);
    for (auto* run : {&large, &small}) {
        Measurement::Settlement settlement;
        run->run(bars, 4, "1", "1");
        if (run->calls != 4 || run->trade_count() != count || !run->last_error().empty()) {
            std::cerr << "NOT COMPARED: expected 4 bars and " << count << " closes, got "
                      << run->calls << " and " << run->trade_count() << ": " << run->last_error() << '\n';
            return false;
        }
        if (!run->bounded || !settlement.bounded(run->bytes, count)) return false;
    }
    if (!small.spilled) {
        std::cerr << "NOT COMPARED: expected spill in all four pools, observed incomplete spill\n";
        return false;
    }
    const Report a(large), b(small);
    if (a.trades_len != count || b.trades_len != count || a.broker_state_hash_len != 4
        || b.broker_state_hash_len != 4 || a.equity_curve_len <= 0
        || a.equity_curve_len != b.equity_curve_len || !a.trades || !b.trades
        || !a.equity_curve || !b.equity_curve || !a.broker_state_hash || !b.broker_state_hash) {
        std::cerr << "NOT COMPARED: report trades " << a.trades_len << '/' << b.trades_len
                  << ", hashes " << a.broker_state_hash_len << '/' << b.broker_state_hash_len
                  << ", curve " << a.equity_curve_len << '/' << b.equity_curve_len << '\n';
        return false;
    }
    for (int i = 0; i < count; ++i) {
        const auto trade = small.get_trade(i);
        if (!same(large.get_trade(i), trade) || !same(a.trades[i], b.trades[i])
            || trade.entry_id != "opening " + std::to_string(i)
            || trade.exit_comment != "settled" || trade.pnl != 4) {
            std::cerr << "different trade at " << i << '\n';
            return false;
        }
    }
    return small.bounded && large.bounded && a.net_profit == b.net_profit
        && a.total_trades == b.total_trades
        && !std::memcmp(&a.metrics, &b.metrics, sizeof(a.metrics))
        && !std::memcmp(a.broker_state_hash, b.broker_state_hash, 4 * sizeof(*a.broker_state_hash))
        && !std::memcmp(a.equity_curve, b.equity_curve, a.equity_curve_len * sizeof(*a.equity_curve));
}
} // namespace

int main() {
    return check(16, 0) && check(64, 512) && check(128, 512) ? 0 : 1;
}
