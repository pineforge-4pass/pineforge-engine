// SPDX-License-Identifier: Apache-2.0
#include "order_link_replay.hpp"

#include <cstring>
#include <iostream>
#include <type_traits>

namespace {
using namespace pineforge;

// Rows 249-273: many placements on the same four bars, not more input bars.
constexpr int placements = 48;
constexpr int bars = 4;
constexpr double absent = std::numeric_limits<double>::quiet_NaN();

// Keep this test buildable against the unpaged link. Count just the old
// vector slots (a lower bound, excluding strings and both reverse maps).
template<class Policy, class = void>
struct Windows {
    static void install(BacktestEngine&, std::size_t) {}
    template<class Run>
    static std::size_t live_names(const Run& run, const std::string& id, std::size_t) {
        run.require_live_id(id);
        // Row 253: all these queued orders have distinct active names.
        return run.machine.orders().size();
    }
    template<class A>
    static bool stage(A& adapter, const source::StagedConfiguration& config, std::size_t bytes) {
        adapter.set_staged_configuration(config);
        // Rows 281-283: even the owned entry slots alone exceed a tiny window.
        return config.inputs.size() * sizeof(InputsMap::value_type) <= bytes
            && config.account_fx_per_quote.size() * (sizeof(double) + sizeof(std::int64_t)) <= bytes;
    }
    template<class Run>
    static bool sample(const Run& run, std::size_t bytes, bool&) {
        const auto resident = run.notes.capacity() * sizeof(run.notes.front())
            + run.texts.capacity() * sizeof(run.texts.front());
        // Memory rule: ordinals and their text share the note allowance.
        if (resident <= bytes) return true;
        std::cerr << "FAIL note bytes " << resident << " exceed " << bytes << '\n';
        return false;
    }
};

template<class Policy>
struct Windows<Policy, std::void_t<typename Policy::LinkWindows>> {
    template<class Run>
    static std::size_t live_names(const Run& run, const std::string& id, std::size_t limit) {
        return run.check_live_id(id, limit);
    }
    template<class A>
    static bool stage(A& adapter, const source::StagedConfiguration& config, std::size_t bytes) {
        typename Policy::LinkWindows policy;
        policy.input_window_bytes = policy.fx_window_bytes = bytes;
        adapter.set_staged_configuration(config, policy);
        const auto usage = adapter.staged_cache_bytes();
        // Memory rule: include the ordered index and both rate columns.
        return usage.first <= bytes && usage.second <= bytes;
    }
    static void install(BacktestEngine& host, std::size_t bytes) {
        typename Policy::LinkWindows policy;
        policy.note_window_bytes = policy.order_window_bytes = bytes;
        policy.settlement_window_bytes = bytes;
        Policy{}.apply_link(host, policy);
    }
    template<class Run>
    static bool sample(const Run& run, std::size_t bytes, bool& spilled) {
        bool disk = true;
        for (const auto& pool : {run.note_pool, run.order_pool, run.settlement_pool}) {
            const auto usage = pool->usage();
            const auto resident = usage.resident_bytes
                + (pool == run.note_pool ? run.borrowed.resident_bytes() : 0);
            // Memory rule: tables, text indexes and their directories share each pool.
            if (resident > bytes) {
                std::cerr << "FAIL link bytes " << resident << " exceed " << bytes << '\n';
                return false;
            }
            disk &= usage.spilled;
        }
        spilled |= disk;
        return true;
    }
};

bool staged_windows() {
    source::StagedConfiguration values;
    for (int i = 0; i < 128; ++i) {
        values.inputs["input-" + std::to_string(127 - i)] = std::string(600 + i, 'a');
        values.account_fx_effective_from_ms.push_back(i * 1000);
        values.account_fx_per_quote.push_back(1.0 + i / 10.0);
    }
    source::PineExecutionAdapter small, large;
    // Rows 274 and 281-283: require a spill for both names and paired rates.
    if (!Windows<CacheDefaults>::stage(small, values, 64)
        || !Windows<CacheDefaults>::stage(large, values, 1024 * 1024)) {
        std::cerr << "FAIL staged snapshot exceeds its input or FX window\n";
        return false;
    }
    BrokerStateHashSink a, b, c;
    large.hash_state(a);
    values.inputs.clear();
    values.account_fx_per_quote.clear();
    values.account_fx_effective_from_ms.clear();
    small.hash_state(b);
    large.set_staged_configuration(values);
    large.hash_state(c);
    // D3/D6: caller edits cannot change the captured bytes; empty is distinct.
    return a.h == b.h && a.h != c.h;
}

struct LinkRun final : source::PineStrategyHost {
    std::size_t budget;
    int calls = 0;
    bool bounded = true, spilled = false;
    std::string standing;
    std::string snapshots;
    explicit LinkRun(std::size_t bytes) : budget(bytes) {
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000'000;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1);
        set_broker_state_hash_recording(true);
        Windows<CacheDefaults>::install(*this, bytes);
    }
    void on_source_bar(const Bar&) override {
        if (!calls) {
            for (int i = 0; i < placements; ++i) {
                const auto id = "cancel" + std::to_string(i);
                link_.order(id, true, 60, absent, 1, id, {}, 0);
            }
            const auto& active = source::OrderLinkTest::active(link_);
            const auto last = "cancel" + std::to_string(placements - 1);
            // Row 253: an already-active candidate past the cap must be admitted.
            const auto limit = budget < 1024 ? 2u : 2u * placements;
            const auto saved = Windows<CacheDefaults>::live_names(active, last, limit);
            // D1: the set must not retain the rest of the book.
            if (saved > limit) {
                std::cerr << "FAIL distinct active names " << saved << '/' << limit << '\n';
                bounded = false;
            }
        } else if (calls == 1) {
            link_.cancel_all();
            for (int i = 0; i < placements; ++i) {
                const auto id = "entry" + std::to_string(i);
                const auto text = std::string(300, 'x') + std::to_string(i % 13);
                link_.order(id, true, absent, absent, 1 + i % 3, text, {}, 0);
            }
            // Rows 257-260, 267: waiting distances; trail starts at birth.
            link_.exit({"guard", {}, absent, absent, absent, absent, 30, absent,
                        absent, 0, 20, {}, "guard", {}, {}, {}});
        } else if (calls == 2) {
            // Rows 269-273: call on held lots in name order, then split
            // the unequal fills across FIFO openings at the next open.
            link_.cancel("guard");
            link_.exit({"take", {}, absent, absent, 105, absent, absent, absent,
                        absent, absent, absent, {}, "exit", {}, {}, {}});
        }
        link_.standing_orders([&](const auto& row) {
            standing.append(row.id).append(row.comment);
            return true;
        });
        // Row 287/D4: the host's door lends the same rows as the link's.
        adapter_.visit_fixture_pending([&](const auto& row) {
            snapshots.append(row.id).append(row.comment);
            return true;
        });
        ++calls;
        bounded &= Windows<CacheDefaults>::sample(source::OrderLinkTest::active(link_), budget, spilled);
    }
};

struct Report : ReportC {
    explicit Report(const LinkRun& run) : ReportC{} { run.fill_report(this); }
    ~Report() { BacktestEngine::free_report(this); }
};

bool link_windows() {
    const Bar feed[] = {{100,100,100,100,1,86400000}, {100,100,100,100,1,86460000},
                        {100,101,99,100,1,86520000}, {106,108,103,105,1,86580000}};
    LinkRun small(64), large(2 * 1024 * 1024);
    for (auto* run : {&small, &large}) {
        run->run(feed, bars, "1", "1");
        // Rows 269-273: a split must produce more slices than openings.
        if (run->calls != bars || run->trade_count() <= placements || !run->last_error().empty()) {
            std::cerr << "NOT COMPARED: bars " << run->calls << '/' << bars << ", trades "
                      << run->trade_count() << "/expected > " << placements << ": " << run->last_error() << '\n';
            return false;
        }
        if (!run->bounded) return false;
    }
    const Report a(small), b(large);
    // Rows 249-273: require disk traffic, aligned closes, and every bar digest.
    if (!small.spilled || small.standing.empty() || !a.trades || !b.trades
        || a.trades_len != b.trades_len || a.trades_len < placements
        || !a.broker_state_hash || !b.broker_state_hash
        || a.broker_state_hash_len != bars || b.broker_state_hash_len != bars) {
        std::cerr << "NOT COMPARED: spill " << small.spilled << "/1, standing bytes "
                  << small.standing.size() << '/' << large.standing.size() << ", trades "
                  << a.trades_len << '/' << b.trades_len << ", hashes "
                  << a.broker_state_hash_len << '/' << b.broker_state_hash_len << '\n';
        return false;
    }
    for (int i = 0; i < a.trades_len; ++i) {
        const auto x = small.get_trade(i), y = large.get_trade(i);
        // D6: text, incarnation, cuts and accounting must survive the spill.
        if (x.entry_id != y.entry_id || x.exit_id != y.exit_id || x.entry_comment != y.entry_comment
            || x.exit_comment != y.exit_comment || x.entry_incarnation != y.entry_incarnation
            || x.qty != y.qty || x.pnl != y.pnl || x.cumulative_pnl != y.cumulative_pnl
            || x.commission != y.commission || x.max_runup != y.max_runup
            || x.max_drawdown != y.max_drawdown || x.open_at_end || y.open_at_end) return false;
    }
    // D6: same pending presentation, reported totals and state fold.
    return !small.snapshots.empty() && small.snapshots == large.snapshots
        && small.standing == large.standing && a.net_profit == b.net_profit
        && !std::memcmp(a.broker_state_hash, b.broker_state_hash, bars * sizeof(*a.broker_state_hash));
}
} // namespace

int main() {
    const bool link = link_windows();
    const bool staged = staged_windows();
    return link && staged ? 0 : 1;
}
