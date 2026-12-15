// R5 lane V19-E witness (b): erasing retired placement rows changes nothing a
// Pine run shows.
//
// The adapter used to keep a placement row for every request a run ever
// placed. V19-E erases the row of a request that is no longer working once
// nothing can read it again, keeping in compact records exactly what later
// logic consults (per-id sequence minima, the consumed-leg and opened-side
// facts, the chain origin, ...). This row is the evidence that the erasure is
// unobservable. Randomized Pine command scripts -- market, limit and stop
// entries re-priced every bar (replace chains), raw orders, entries and raw
// orders in OCA groups of both effects, strategy.exit brackets from an id or
// from every entry (dynamic, percent and explicit per-origin quantity legs,
// profit/loss tick legs anchored to the parent's fill, trailing legs,
// re-issued at moving levels, some issued while the parent is flat),
// reversals between cohorts, closes by id, by quantity and immediately,
// close_all, cancels by id, cancel_all and bracket cancels -- run on the chart
// and magnifier paths, flat and leveraged (margin calls, brackets suspended
// and revived), with one and two pyramiding slots, under
// process_orders_on_close and calc_on_order_fills. Every bar the run's
// observable state is folded into a transcript: every command event the
// kernel recorded since the last bar (NativeStrategyHost::native_events: every
// submit, replace, cancel, refusal, fill and binding the adapter caused -- its
// decisions; the C spelling strategy_native_events_v1 refuses a Pine host),
// every pending order the public projection shows (strategy_pending_order_get,
// the pf_pending_order_v1_t mirror byte for byte), every working request
// (native_working_requests: its definition, remaining units and trigger
// state), the position, its average price, the equity and the counts; at the
// end every closed trade (every field), the equity curve and the
// market-admission journal. Hash values are deliberately NOT part of the
// transcript: v19-E folds live adapter state, so they move once.
//
//   1. Each configuration's transcript digest is pinned: harvested on the
//      lane's base be372243 (engine_script_run_v19, pineforge-source-adapter/v3,
//      every row retained) by this TU compiled with -DPINEFORGE_V19E_HARVEST,
//      which prints the observed digests as the initializers of
//      test_adapter_live_state_equivalence_data.hpp instead of checking them.
//      Rebuild them the same way; never edit one by hand to make a run pass.
//   2. Each configuration also runs with the erasure switched off
//      (source::detail::set_retain_retired_rows, src/source/
//      pine_placement_retention.hpp): the two transcripts must be equal bar
//      for bar.
//   3. The erasure is not vacuous: across the battery rows were erased, and
//      what a run retains when it ends stays within a live bound.
//
// Fail-before, this TU without the harvest switch compiled against the base
// tree be372243 (a git archive): the erasure and its switch do not exist --
//   test_adapter_live_state_equivalence.cpp:54:10: fatal error:
//   '../src/source/pine_placement_retention.hpp' file not found
#include <pineforge/native_c_api.h>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>
#include "order_link_replay.hpp"

#ifndef PINEFORGE_V19E_HARVEST
#include "../src/source/pine_placement_retention.hpp"
#endif

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <limits>
#include <string>
#include <vector>
#include "retirement_cursor_fragments.hpp"

namespace {
using namespace pineforge;

template<class Tag, typename Tag::type Member>
struct PrivateAccess {
    friend typename Tag::type access(Tag) { return Member; }
};

struct PlacementTag {
    using type = source::PlacementTable source::PineExecutionAdapter::*;
    friend type access(PlacementTag);
};
template struct PrivateAccess<PlacementTag, &source::PineExecutionAdapter::placement_>;

int failures = 0;
int checks = 0;
#define CHECK(condition) do {                                                  \
    ++checks;                                                                  \
    if (!(condition)) {                                                        \
        std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #condition); \
        ++failures;                                                            \
    }                                                                          \
} while (0)

constexpr double kNa = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t T0 = 1736121600000LL;

struct CountedOrigins {
    const std::vector<std::uint64_t>& values;
    mutable std::size_t reads = 0;
    mutable std::size_t advances = 0;
    struct Cursor {
        const CountedOrigins* owner;
        std::size_t offset;
        bool operator!=(const Cursor& other) const { return offset != other.offset; }
        std::uint64_t operator*() const {
            ++owner->reads;
            return owner->values.at(offset);
        }
        Cursor& operator++() {
            ++owner->advances;
            ++offset;
            return *this;
        }
    };
    Cursor begin() const { return {this, 0}; }
    Cursor end() const { return {this, values.size()}; }
};

void retirement_cursor_checks(const source::PlacementTable& table) {
    std::vector<std::uint64_t> visited;
    table.visit_rows([&](std::uint64_t incarnation, const auto&) {
        CHECK(visited.empty() || visited.back() < incarnation);
        visited.push_back(incarnation);
        return false;
    });
    for (const auto& origins : std::vector<std::vector<std::uint64_t>>{
            {}, {1}, {17, 65, 128}, {2, 18, 66, 90, 129},
            {1, 2, 16, 17, 18, 64, 65, 66, 88, 89, 90, 127, 128, 129}}) {
        for (std::size_t skip = 0; skip <= 4; ++skip) {
            CountedOrigins prepass{origins}, candidates{origins}, roots{origins};
            auto prepass_cursor = prepass.begin();
            auto candidate_cursor = candidates.begin();
            auto root_cursor = roots.begin();
            std::size_t queried = 0;
            for (const auto incarnation : visited) {
                if (skip != 0 && incarnation % skip == 0) continue;
                const bool expected = std::binary_search(origins.begin(), origins.end(), incarnation);
                CHECK(prepass_membership(prepass_cursor, prepass, incarnation) == !expected);
                CHECK(candidate_membership(candidate_cursor, candidates, incarnation) == expected);
                CHECK(root_membership(root_cursor, roots, incarnation) == !expected);
                ++queried;
            }
            for (const auto* counted : {&prepass, &candidates, &roots}) {
                CHECK(counted->advances <= origins.size());
                CHECK(counted->reads <= 2 * queried + origins.size());
            }
        }
    }
}

void placement_visit_checks() {
    source::PlacementTable table;
    const auto compare = [&] {
        std::vector<std::pair<std::uint64_t, const source::PlacementSnapshot*>> expected;
        const source::PlacementTable& rows = table;
        for (const auto& row : rows) expected.emplace_back(row.first, &row.second);
        std::vector<std::pair<std::uint64_t, const source::PlacementSnapshot*>> visited;
        rows.visit_rows([&](std::uint64_t incarnation, const auto& snapshot) {
            static_assert(std::is_const_v<std::remove_reference_t<decltype(snapshot)>>);
            CHECK(snapshot.command_sequence == incarnation);
            CHECK(visited.empty() || visited.back().first < incarnation);
            visited.emplace_back(incarnation, &snapshot);
            return false;
        });
        CHECK(visited == expected);
        retirement_cursor_checks(rows);
        for (std::size_t limit = 1; limit <= expected.size(); ++limit) {
            visited.clear();
            rows.visit_rows([&](std::uint64_t incarnation, const auto& snapshot) {
                visited.emplace_back(incarnation, &snapshot);
                return visited.size() == limit;
            });
            CHECK(visited.size() == limit);
            CHECK(std::equal(visited.begin(), visited.end(), expected.begin()));
        }
    };
    compare();
    for (std::uint64_t incarnation = 1; incarnation <= 128; ++incarnation) {
        source::PlacementSnapshot snapshot;
        snapshot.command_sequence = incarnation;
        table.try_emplace(incarnation, std::move(snapshot));
    }
    compare();
    for (std::uint64_t incarnation = 1; incarnation <= 128; ++incarnation) {
        if (incarnation != 1 && incarnation != 17 && incarnation != 65
            && incarnation != 89 && incarnation != 128) table.erase(incarnation);
    }
    compare();
    table.compact();
    compare();
    table.erase(17);
    table.erase(65);
    table.compact();
    compare();
    table.clear();
    compare();
}

struct Rng {
    std::uint64_t state;
    explicit Rng(std::uint64_t seed)
        : state(seed * 0x9E3779B97F4A7C15ull ^ 0x2545F4914F6CDD1Dull) {
        if (state == 0) state = 1;
    }
    std::uint64_t next() {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return state;
    }
    int below(int n) { return static_cast<int>(next() % static_cast<std::uint64_t>(n)); }
    int between(int lo, int hi) { return lo + below(hi - lo + 1); }
    bool percent(int p) { return below(100) < p; }
};

double ticks(long count) { return static_cast<double>(count) * 0.25; }

enum class Family { Reversals, Brackets, Chains, Revival };

const char* family_name(Family family) {
    switch (family) {
    case Family::Reversals: return "reversals";
    case Family::Brackets: return "brackets";
    case Family::Chains: return "chains";
    case Family::Revival: return "revival";
    }
    return "?";
}

struct Config {
    std::uint64_t seed = 1;
    Family family = Family::Reversals;
    int bars = 320;
    bool magnifier = false;
    bool margin = false;
    bool process_on_close = false;
    bool calc_on_fills = false;
    int pyramiding = 1;
    // Family::Revival (R5 lane V19-D, --margin-revival): 0 plays a seeded
    // script, 1-6 a directed one on a fixed tape (5 and 6 are 2 and 4
    // without the strategy.cancel, R5 lane B-ADAPTER).
    int variant = 0;
};

// Quarter-tick bars: a random walk with occasional gaps and, when the
// configuration is leveraged, three slides of about a fifth of the price.
std::vector<Bar> revival_tape(const Config& config);

std::vector<Bar> make_tape(const Config& config) {
    if (config.family == Family::Revival) return revival_tape(config);
    Rng rng(config.seed ^ 0x7A3F11C5D2E90B47ull);
    std::vector<Bar> bars;
    bars.reserve(static_cast<std::size_t>(config.bars));
    long price = 400;
    for (int index = 0; index < config.bars; ++index) {
        long open = price;
        if (rng.percent(7)) open += rng.percent(50) ? rng.between(3, 12) : -rng.between(3, 12);
        long drift = rng.between(-5, 5);
        if (config.margin && ((index >= 50 && index < 62) || (index >= 140 && index < 150)
                              || (index >= 240 && index < 250)))
            drift = -rng.between(6, 9);
        long close = open + drift;
        if (open < 120) open = 120;
        if (close < 120) close = 120;
        const long high = (open > close ? open : close) + rng.between(0, 3);
        const long low = (open < close ? open : close) - rng.between(0, 3);
        Bar bar{};
        bar.open = ticks(open);
        bar.high = ticks(high);
        bar.low = ticks(low);
        bar.close = ticks(close);
        bar.volume = 1.0;
        bar.timestamp = T0 + static_cast<std::int64_t>(index) * 60000;
        bars.push_back(bar);
        price = close;
    }
    return bars;
}

// R5 lane V19-D: Family::Revival's tapes, daily bars at 0.01 ticks. The
// directed variants play one fixed tape: the short fills at bar 2's open
// (100.00), bar 3 gaps up (101.50) so the pair signalled at bar 2 is dropped
// (all-in 99 x 101.50 > 9,880), bars 4-7 stay under every stop, and bar 8
// rallies to 116.00, past the 112.50 at which the short's equity no longer
// covers its margin. The seeded tapes walk in cents with gaps and rallies.
std::vector<Bar> revival_tape(const Config& config) {
    std::vector<Bar> bars;
    const auto push = [&](double open, double high, double low, double close) {
        Bar bar{};
        bar.open = open;
        bar.high = high;
        bar.low = low;
        bar.close = close;
        bar.volume = 1.0;
        bar.timestamp = T0 + static_cast<std::int64_t>(bars.size()) * 86400000;
        bars.push_back(bar);
    };
    if (config.variant != 0) {
        push(100.00, 100.20, 99.80, 100.00);
        push(100.00, 100.20, 99.80, 100.00);
        push(100.00, 100.50, 99.70, 100.50);
        push(101.50, 103.00, 100.80, 102.00);
        for (int index = 0; index < 4; ++index) push(102.00, 102.50, 101.50, 102.00);
        push(102.00, 116.00, 101.80, 115.00);
        push(115.00, 115.50, 114.50, 115.00);
        push(115.00, 115.50, 114.50, 115.00);
        return bars;
    }
    Rng rng(config.seed ^ 0x5EED0F0F1234ABCDull);
    long cents = 10000;
    for (int index = 0; index < config.bars; ++index) {
        long open = cents;
        if (rng.percent(10)) {
            // One draw per statement: the operands of '*' are unsequenced.
            const int sign = rng.percent(60) ? 1 : -1;
            open += sign * rng.between(100, 300);
        }
        long drift = rng.between(-80, 80);
        if (rng.percent(6)) drift = rng.between(600, 1400);
        if (rng.percent(3)) drift = -rng.between(600, 1400);
        long close = open + drift;
        if (open < 3000) open = 3000;
        if (close < 3000) close = 3000;
        const long high = (open > close ? open : close) + rng.between(0, 60);
        const long low = (open < close ? open : close) - rng.between(0, 60);
        push(0.01 * static_cast<double>(open), 0.01 * static_cast<double>(high),
             0.01 * static_cast<double>(low), 0.01 * static_cast<double>(close));
        cents = close;
    }
    return bars;
}

struct Fold {
    std::uint64_t h = 1469598103934665603ull;
    void bytes(const void* data, std::size_t size) {
        const auto* p = static_cast<const unsigned char*>(data);
        for (std::size_t i = 0; i < size; ++i) {
            h ^= p[i];
            h *= 1099511628211ull;
        }
    }
    void u(std::uint64_t v) { bytes(&v, sizeof v); }
    void i(std::int64_t v) { bytes(&v, sizeof v); }
    void d(double v) {
        std::uint64_t bits = 0;
        std::memcpy(&bits, &v, sizeof bits);
        u(bits);
    }
    void s(const std::string& v) { u(v.size()); bytes(v.data(), v.size()); }
    void cs(const char* v) { s(v ? std::string(v) : std::string("\x01null")); }
};

class ScriptHost final : public source::PineStrategyHost {
public:
    explicit ScriptHost(const Config& config) : config_(config), rng_(config.seed) {
        // This placement-retirement witness compares every historical admission
        // reflection leaf to its original literals, so opt into that projection.
        market_admission_journal().retain_full_observation_history();
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        if (config.family == Family::Revival) {
            // tests/test_dropped_reversal_mc_first_l4c.cpp's broker: all-in
            // default sizing, 1x margin both sides, margin calls on.
            set_syminfo_mintick(0.01);
            source::PineStrategyConfig pine;
            pine.initial_capital = 10000.0;
            pine.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
            pine.default_qty_value = 100.0;
            pine.pyramiding = 0;
            configure_pine_strategy(pine);
            set_margin_call_enabled(true);
            return;
        }
        set_syminfo_mintick(0.25);
        source::PineStrategyConfig pine;
        pine.initial_capital = config.margin ? 20000.0 : 1000000.0;
        pine.default_qty_type = static_cast<int>(QtyType::FIXED);
        pine.default_qty_value = config.margin ? 700.0
            : (config.family == Family::Brackets ? 2.0 : 1.0);
        pine.pyramiding = config.pyramiding;
        pine.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        pine.commission_value = 0.25;
        pine.process_orders_on_close = config.process_on_close;
        pine.calc_on_order_fills = config.calc_on_fills;
        if (config.margin) {
            pine.margin_long = 25.0;
            pine.margin_short = 25.0;
        }
        configure_pine_strategy(pine);
    }

    std::vector<std::uint64_t> transcript;
    bool inspect_reissues = false;
    long repriced = 0, kept = 0;
    long commands = 0;
    using Stops = std::vector<std::pair<double, double>>; // price and working units
    using Liquidations = std::vector<std::tuple<int, double, double>>; // bar, price, units
    std::vector<Stops> stops_by_bar;
    Liquidations liquidations;

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.definition->origin == native_order::RequestOrigin::KernelLiquidation)
            liquidations.emplace_back(fill.interval_index(), fill.resolved_price, fill.closed_units);
    }

    void on_source_bar(const Bar& bar) override {
        switch (config_.family) {
        case Family::Reversals: reversals(bar); break;
        case Family::Brackets: brackets(bar); break;
        case Family::Chains: chains(bar); break;
        case Family::Revival: revival(bar); break;
        }
        transcript.push_back(observe());
        if (config_.family == Family::Revival) {
            auto& stops = stops_by_bar.emplace_back();
            const auto& view = pending_intent_view();
            for (int i = 0; i < view.size(); ++i) {
                pf_pending_order_v1_t order{};
                CHECK(view.copy_v1(i, &order) == 0);
                if (std::strcmp(order.id, "X") == 0)
                    stops.emplace_back(order.stop_price, order.qty);
            }
        }
    }

    // The run's final observable state: the last bar's readbacks, every
    // closed trade, the equity curve and the market-admission journal.
    std::uint64_t finish() {
        Fold f;
        f.u(observe_final());
        f.u(transcript.size());
        for (const auto value : transcript) f.u(value);
        finish_tail(f);
        return f.h;
    }

private:
    template <class F>
    void finish_tail(F& f) {
        f.s(last_error());
        f.u(static_cast<std::uint64_t>(trade_count()));
        for (int index = 0; index < trade_count(); ++index) {
            const Trade& t = get_trade(index);
            f.i(t.entry_time); f.i(t.exit_time); f.d(t.entry_price); f.d(t.exit_price);
            f.d(t.qty); f.d(t.pnl); f.d(t.pnl_pct); f.u(t.is_long ? 1 : 0);
            f.i(t.entry_bar_index); f.i(t.exit_bar_index); f.s(t.entry_id);
            f.s(t.entry_comment); f.s(t.exit_comment); f.s(t.exit_id);
            f.u(t.exit_from_bracket ? 1 : 0); f.d(t.max_runup); f.d(t.max_drawdown);
            f.d(t.commission); f.u(t.entry_incarnation); f.u(t.open_at_end ? 1 : 0);
            f.u(static_cast<std::uint64_t>(t.close_cause));
        }
        f.u(equity_curve_.size());
        for (const auto& point : equity_curve_) f.bytes(&point, sizeof point);
        for (const auto& field : market_admission_fields()) {
            f.s(field.path);
            f.u(field.value.index());
            if (const auto* u = std::get_if<std::uint64_t>(&field.value)) f.u(*u);
            else if (const auto* i = std::get_if<std::int64_t>(&field.value)) f.i(*i);
            else if (const auto* d = std::get_if<double>(&field.value)) f.d(*d);
            else f.s(std::get<std::string>(field.value));
        }
    }

public:
    // observe() after the run: every readback but the events, whose tail a
    // retention window may already have retired.
    std::uint64_t observe_final() {
        event_cursor_ = std::numeric_limits<std::uint64_t>::max();
        return observe();
    }

    std::size_t retained_rows() const { return (adapter_.*access(PlacementTag{})).size(); }
    std::uint64_t placed_rows() const { return (adapter_.*access(PlacementTag{})).high_water(); }

private:
    pf_strategy_t c_handle() {
        return static_cast<pf_strategy_t>(static_cast<BacktestEngine*>(this));
    }

    // Everything the run shows at this bar's source callback.
    std::uint64_t observe() {
        Fold f;
        // Every command event the kernel recorded since the last callback.
        // Only commands: driver and account rows are a retention choice of
        // the run, not a decision of the adapter.
        for (const auto& row : native_events(event_cursor_)) {
            if (row.ordinal > event_cursor_) event_cursor_ = row.ordinal;
            if (!row.command) continue;
            fold_command(f, *row.command);
        }
        observe_tail(f);
        return f.h;
    }

    // observe()'s readbacks after the events.
    template <class F>
    void observe_tail(F& f) {
        const int pending = strategy_pending_orders_len(c_handle());
        f.i(pending);
        for (int index = 0; index < pending; ++index) {
            pf_pending_order_v1_t row;
            std::memset(&row, 0, sizeof row);
            f.i(strategy_pending_order_get(c_handle(), index, &row, sizeof row));
            f.bytes(&row, sizeof row);
        }
        const auto working = native_working_requests();
        f.u(working.size());
        for (const auto& row : working) {
            fold_definition(f, row.definition);
            f.u(row.remaining.index());
            if (const auto* units = std::get_if<native_order::RemainingProjectionUnits>(&row.remaining))
                f.d(units->q);
            f.u(row.trigger_state.index());
        }
        f.d(live_position_size());
        f.d(position_avg_price());
        f.d(live_current_equity());
        f.i(trade_count());
        f.i(pending_order_count());
    }

    static void fold_request(Fold& f, const native_order::Request& request) {
        f.u(request.intent.index());
        f.u(request.trigger.index());
        if (const auto* limit = std::get_if<native_order::Limit>(&request.trigger)) f.d(limit->price);
        else if (const auto* stop = std::get_if<native_order::Stop>(&request.trigger)) f.d(stop->price);
        else if (const auto* both = std::get_if<native_order::StopLimit>(&request.trigger)) {
            f.d(both->stop); f.d(both->limit);
        } else if (const auto* trail = std::get_if<native_order::Trail>(&request.trigger)) {
            f.d(trail->offset);
            f.u(trail->arm_price.has_value() ? 1 : 0);
            if (trail->arm_price) f.d(*trail->arm_price);
        }
        f.s(request.label);
        f.s(request.comment);
        f.u(request.owner.index());
        f.u(request.group.index());
        f.u(request.capacity.index());
    }

    static void fold_definition(Fold& f, const native_order::DefinitionRef& definition) {
        if (!definition) {
            f.u(0);
            return;
        }
        f.u(definition->handle.incarnation);
        fold_request(f, definition->request);
    }

    // One command event, by its alternative's own facts.
    static void fold_command(Fold& f, const native_order::CommandEvent& command) {
        f.u(command.index());
        std::visit([&](const auto& event) {
            using Event = std::decay_t<decltype(event)>;
            f.u(event.ordinal);
            if constexpr (std::is_same_v<Event, native_order::AcceptedEvent>
                          || std::is_same_v<Event, native_order::NoEffectEvent>
                          || std::is_same_v<Event, native_order::CloseBoundEvent>
                          || std::is_same_v<Event, native_order::ArmedEvent>
                          || std::is_same_v<Event, native_order::QuantityBoundEvent>
                          || std::is_same_v<Event, native_order::TermsResolvedEvent>) {
                fold_definition(f, event.definition);
            } else if constexpr (std::is_same_v<Event, native_order::RejectedEvent>) {
                fold_request(f, event.request);
                f.u(static_cast<std::uint64_t>(event.reason));
            } else if constexpr (std::is_same_v<Event, native_order::ReplacedEvent>) {
                fold_definition(f, event.predecessor_definition);
                fold_definition(f, event.successor_definition);
            } else if constexpr (std::is_same_v<Event, native_order::ReplaceRejectedEvent>) {
                fold_definition(f, event.live_definition);
                fold_request(f, event.attempted);
                f.u(static_cast<std::uint64_t>(event.reason));
            } else if constexpr (std::is_same_v<Event, native_order::CancelledEvent>) {
                fold_definition(f, event.definition);
                f.u(static_cast<std::uint64_t>(event.reason));
            } else if constexpr (std::is_same_v<Event, native_order::NotWorkingEvent>
                                 || std::is_same_v<Event, native_order::InvalidHandleEvent>) {
                f.u(event.target.incarnation);
            } else if constexpr (std::is_same_v<Event, native_order::MatchRejectedEvent>) {
                fold_definition(f, event.definition);
                f.u(static_cast<std::uint64_t>(event.reason));
                f.i(event.cursor.point.interval_index);
                f.i(event.cursor.point.input_interval_index);
            } else if constexpr (std::is_same_v<Event, native_order::ExecutionAppliedEvent>) {
                fold_definition(f, event.definition);
                f.d(event.raw_price); f.d(event.resolved_price); f.d(event.closed_units);
                f.d(event.opened_units); f.u(event.first_trade_index);
                f.u(event.closed_trade_count); f.u(event.terminal ? 1 : 0);
                f.i(event.cycle_before); f.i(event.cycle_after);
                f.i(event.cursor.point.interval_index);
                f.u(static_cast<std::uint64_t>(event.cursor.point.path_phase));
            } else if constexpr (std::is_same_v<Event, native_order::ActivatedEvent>) {
                fold_definition(f, event.definition);
                f.u(static_cast<std::uint64_t>(event.kind));
                f.d(event.reached_price);
            } else if constexpr (std::is_same_v<Event, native_order::ReservationReducedEvent>
                                 || std::is_same_v<Event, native_order::DeferredGroupAdjustmentEvent>) {
                fold_definition(f, event.definition);
                f.u(event.recipient.incarnation);
            } else if constexpr (std::is_same_v<Event, native_order::MarginCallEvent>) {
                fold_definition(f, event.definition);
                f.d(event.mark); f.d(event.units); f.d(event.position_after);
            } else if constexpr (std::is_same_v<Event, native_order::NativeRiskEvent>) {
                f.u(static_cast<std::uint64_t>(event.kind));
                f.d(event.observed);
            }
        }, command);
    }

    const char* long_id() { return rng_.percent(70) ? "L" : "L2"; }
    const char* short_id() { return rng_.percent(70) ? "S" : "S2"; }
    const char* any_id() {
        static const char* const ids[] = {"L", "L2", "S", "S2", "B"};
        return ids[rng_.below(5)];
    }
    const char* group() { return rng_.percent(50) ? "g1" : "g2"; }
    double near(const Bar& bar, int lo, int hi) {
        return bar.close + ticks(rng_.percent(50) ? rng_.between(lo, hi) : -rng_.between(lo, hi));
    }

    // Reversals between cohorts, an id that opens on both sides, priced
    // entries in OCA groups, brackets on the live side and brackets issued
    // while flat, closes and cancels.
    void reversals(const Bar& bar) {
        const double position = live_position_size();
        if (rng_.percent(35)) {
            ++commands;
            if (rng_.percent(50)) strategy_entry(long_id(), true);
            else strategy_entry(short_id(), false);
        }
        if (rng_.percent(10)) { ++commands; strategy_entry("B", rng_.percent(50)); }
        if (rng_.percent(12)) {
            ++commands;
            const bool buy = rng_.percent(50);
            const double level = near(bar, 1, 10);
            const bool limit = rng_.percent(50);
            const bool oca = rng_.percent(40);
            const char* id = buy ? long_id() : short_id();
            const char* oca_name = oca ? group() : "";
            const int oca_type = oca ? (rng_.percent(60) ? 1 : 2) : 0;
            strategy_entry(id, buy, limit ? level : kNa, limit ? kNa : level, kNa, {}, oca_name,
                           oca_type);
        }
        if (position != 0.0 && rng_.percent(45)) {
            ++commands;
            const bool is_long = position > 0.0;
            const char* from = is_long ? long_id() : short_id();
            const double width = ticks(rng_.between(4, 24));
            const double limit = is_long ? bar.close + width : bar.close - width;
            const double stop = is_long ? bar.close - width : bar.close + width;
            if (rng_.percent(60)) {
                strategy_exit(is_long ? "xl" : "xs", from, limit, stop);
            } else {
                strategy_exit(is_long ? "ql" : "qs", from, limit, stop, kNa, kNa, kNa, 100.0,
                              {}, 1.0, rng_.percent(50) ? "eg" : "");
            }
        }
        if (position == 0.0 && rng_.percent(12)) {
            ++commands;
            const bool buy = rng_.percent(50);
            const double width = ticks(rng_.between(4, 24));
            strategy_exit("xf", buy ? long_id() : short_id(), bar.close + width,
                          bar.close - width);
        }
        if (position != 0.0 && rng_.percent(8)) {
            ++commands;
            if (rng_.percent(50)) {
                strategy_close(any_id(), {}, 1.0);
            } else {
                const char* id = any_id();
                const bool immediately = rng_.percent(30);
                strategy_close(id, {}, kNa, 50.0, immediately);
            }
        }
        if (rng_.percent(3)) { ++commands; strategy_close_all(); }
        if (rng_.percent(5)) { ++commands; strategy_cancel(any_id()); }
        if (rng_.percent(2)) { ++commands; strategy_cancel_all(); }
        if (rng_.percent(6)) {
            ++commands;
            const bool buy = rng_.percent(50);
            const double limit = rng_.percent(50) ? near(bar, 1, 6) : kNa;
            strategy_order("o", buy, 1.0, limit);
        }
        if (rng_.percent(3)) { ++commands; strategy_exit_cancel_bracket("xl", "L"); }
    }

    // Per-origin quantity brackets around the fill price, re-issued at moving
    // levels (the oca-multi-bracket shape), a percent bracket, legs issued
    // while the parent is flat, pyramiding adds, bracket cancels, closes and
    // an occasional reversal.
    void bracket(const char* id, const char* from, double limit, double stop, const char* group) {
        const auto& machine = source::OrderLinkTest::active(link_).machine;
        const auto before = machine.state().tail;
        std::vector<order_machine::Lot> lots;
        if (inspect_reissues) lots = machine.lots();
        strategy_exit(id, from, limit, stop, kNa, kNa, kNa, 100.0, {}, 1.0, group);
        if (!inspect_reissues) return;
        for (const auto& lot : lots) {
            if (lot.id != from) continue;
            for (const auto& old : lot.exits) {
                if (old.terms.key != id || old.asleep) continue;
                const auto& now = machine.lots();
                const auto owner = std::find_if(now.begin(), now.end(),
                    [&](const auto& l) { return l.number == lot.number; });
                CHECK(owner != now.end());
                if (owner == now.end()) continue;
                const auto& exits = owner->exits;
                const auto next = std::find_if(exits.begin(), exits.end(),
                    [&](const auto& x) { return x.number == old.number; });
                CHECK(next != exits.end());
                if (next == exits.end()) continue;
                CHECK(next->terms.key == id && next->work.size() == 2);
                for (const auto& prev : old.work) {
                    for (const auto& leg : next->work) {
                        if (prev.kind != leg.kind || !prev.steps || !leg.steps) continue;
                        if (prev.level == leg.level && prev.steps == leg.steps) {
                            CHECK(leg.place == prev.place);
                            ++kept;
                        } else {
                            CHECK(leg.place > before);
                            ++repriced;
                        }
                    }
                }
            }
        }
    }

    void brackets(const Bar& bar) {
        const double position = live_position_size();
        if (position == 0.0 && rng_.percent(15)) {
            ++commands;
            strategy_exit("X_P", "L", bar.close + 2.0, bar.close - 2.0, kNa, kNa, kNa, 100.0,
                          {}, 1.0, "GRP_P");
        }
        if (position == 0.0 && rng_.percent(30)) {
            ++commands;
            if (rng_.percent(80)) strategy_entry("L", true, kNa, kNa, rng_.percent(50) ? 2.0 : 3.0);
            else strategy_entry("S", false, kNa, kNa, 2.0);
        }
        if (position > 0.0 && config_.pyramiding > 1 && rng_.percent(8)) {
            ++commands;
            strategy_entry(rng_.percent(50) ? "L" : "L2", true, kNa, kNa, 1.0);
        }
        if (position != 0.0) {
            const bool is_long = position > 0.0;
            const char* from = is_long ? "L" : "S";
            const double entry = position_avg_price();
            const double sign = is_long ? 1.0 : -1.0;
            const double tight = ticks(rng_.between(2, 6));
            const double wide = ticks(rng_.between(12, 24));
            if (rng_.percent(85)) {
                ++commands;
                bracket("X_A", from, entry + sign * tight, entry - sign * tight, "GRP_A");
            }
            if (rng_.percent(85)) {
                ++commands;
                bracket("X_B", from, entry + sign * wide, entry - sign * wide, "GRP_B");
            }
            if (rng_.percent(20)) {
                ++commands;
                strategy_exit("X_C", rng_.percent(50) ? from : "", entry + sign * wide,
                              entry - sign * tight, kNa, kNa, kNa, 50.0);
            }
            if (rng_.percent(4)) { ++commands; strategy_exit_cancel_bracket("X_B", from); }
            if (rng_.percent(3)) { ++commands; strategy_close(from, {}, 1.0); }
            if (rng_.percent(2)) { ++commands; strategy_close_all(); }
            if (rng_.percent(3)) {
                ++commands;
                strategy_entry(is_long ? "S" : "L", !is_long, kNa, kNa, 2.0);
            }
        }
        if (rng_.percent(2)) { ++commands; strategy_cancel(rng_.percent(50) ? "L" : "S"); }
    }

    // Entries re-priced every bar (replace chains of limit and stop entries),
    // raw orders in OCA reduce groups, relative exits (profit/loss ticks,
    // anchored to the parent's fill), trailing exits, immediate closes and
    // whole-book closes.
    void chains(const Bar& bar) {
        const double position = live_position_size();
        if (position == 0.0 && rng_.percent(80)) {
            ++commands;
            const bool buy = rng_.percent(55);
            const double level = buy ? bar.close - ticks(rng_.between(1, 6))
                                     : bar.close + ticks(rng_.between(1, 6));
            if (rng_.percent(60)) strategy_entry(buy ? "CL" : "CS", buy, level);
            else strategy_entry(buy ? "CL" : "CS", buy, kNa, buy ? bar.close + ticks(3)
                                                                  : bar.close - ticks(3));
        }
        if (rng_.percent(10)) {
            ++commands;
            const char* id = rng_.percent(50) ? "R1" : "R2";
            const bool buy = rng_.percent(50);
            const double limit = near(bar, 2, 8);
            strategy_order(id, buy, 1.0, limit, kNa, "reduce", 2);
        }
        if (position != 0.0) {
            const bool is_long = position > 0.0;
            const char* from = is_long ? "CL" : "CS";
            if (rng_.percent(50)) {
                ++commands;
                const double profit = static_cast<double>(rng_.between(4, 16));
                const double loss = static_cast<double>(rng_.between(4, 16));
                strategy_exit("rel", from, kNa, kNa, kNa, kNa, kNa, 100.0, {}, kNa, {}, profit,
                              loss);
            }
            if (rng_.percent(25)) {
                ++commands;
                const double points = static_cast<double>(rng_.between(2, 8));
                const double offset = static_cast<double>(rng_.between(1, 4));
                strategy_exit("trail", from, kNa, kNa, points, offset);
            }
            if (rng_.percent(6)) {
                ++commands;
                strategy_close(from, {}, kNa, 50.0, true);
            }
            if (config_.pyramiding > 1 && rng_.percent(10)) {
                ++commands;
                strategy_entry(from, is_long, kNa, kNa, 1.0);
            }
        }
        if (rng_.percent(3)) { ++commands; strategy_close_all(); }
        if (rng_.percent(4)) { ++commands; strategy_cancel(rng_.percent(50) ? "CL" : "CS"); }
        if (rng_.percent(2)) { ++commands; strategy_cancel_all(); }
        if (rng_.percent(3)) { ++commands; strategy_exit_cancel_bracket("rel", "CL"); }
    }

    // A turn refused at the gap leaves the short's stop asleep. Before
    // the rally the script replaces it, cancels it or leaves it alone.
    // Try both a waiting exit and one placed after the short opens.
    void revival(const Bar& bar) {
        const int i = pine_bar_index();
        const double position = live_position_size();
        if (config_.variant != 0) {
            // 5 and 6 play 2 and 4 with the exit left standing.
            const bool keep = config_.variant >= 5;
            const int shape = config_.variant == 5 ? 2 : config_.variant == 6 ? 4
                                                        : config_.variant;
            const bool quantity = shape >= 3;
            const bool again = shape == 1 || shape == 3;
            const auto place = [&](double stop) {
                ++commands;
                if (quantity) strategy_exit("X", "S", kNa, stop, kNa, kNa, kNa, 100.0, {}, 80.0);
                else strategy_exit("X", "S", kNa, stop);
            };
            if (i == 1) {
                ++commands;
                strategy_entry("S", false, kNa, kNa, 80.0);
                if (!quantity) place(105.0);
            }
            if (i == 2) {
                if (quantity) place(105.0);
                commands += 2;
                strategy_entry("L", true);
                strategy_close("S", "Reverse to Long");
            }
            if (i == 4 && !keep) { ++commands; strategy_cancel("X"); }
            if (again && i >= 4 && i <= 7 && position < 0.0) place(125.0 + i);
            return;
        }
        (void)bar;
        const bool is_short = position < 0.0;
        const char* id = is_short ? "S" : "L";
        const double sign = is_short ? 1.0 : -1.0;
        if (position == 0.0 && rng_.percent(40)) {
            ++commands;
            const bool sell = rng_.percent(70);
            strategy_entry(sell ? "S" : "L", !sell, kNa, kNa,
                           static_cast<double>(rng_.between(60, 90)));
            if (rng_.percent(50)) {
                ++commands;
                const double stop = bar.close + (sell ? 1.0 : -1.0) * rng_.between(3, 9);
                if (rng_.percent(50)) strategy_exit("X", sell ? "S" : "L", kNa, stop);
                else strategy_exit("X", sell ? "S" : "L", kNa, stop, kNa, kNa, kNa, 100.0, {},
                                   80.0);
            }
            return;
        }
        if (position == 0.0) return;
        if (rng_.percent(12)) { ++commands; strategy_cancel("X"); }
        if (rng_.percent(45)) {
            ++commands;
            // A few levels only, so a re-placement sometimes keeps the stop.
            const double stop = bar.close + sign * static_cast<double>(4 + 2 * rng_.below(3));
            if (rng_.percent(50)) strategy_exit("X", id, kNa, stop);
            else strategy_exit("X", id, kNa, stop, kNa, kNa, kNa, 100.0, {}, 80.0);
        }
        if (rng_.percent(7)) {
            commands += 2;
            strategy_entry(is_short ? "L" : "S", is_short);
            strategy_close(id, "Reverse");
        }
        if (rng_.percent(3)) { ++commands; strategy_exit_cancel_bracket("X", id); }
        if (rng_.percent(2)) { ++commands; strategy_close_all(); }
    }

    Config config_;
    Rng rng_;
    std::uint64_t event_cursor_ = 0;
};

struct Outcome {
    std::vector<std::uint64_t> transcript;
    std::uint64_t digest = 0;
    long repriced = 0, kept = 0;
    long commands = 0;
    int trades = 0;
    std::size_t retained = 0;
    std::uint64_t placed = 0;
    std::uint64_t erased = 0;
    std::string error;
    ScriptHost::Liquidations liquidations;
    std::vector<ScriptHost::Stops> stops_by_bar;
    std::vector<Trade> closed;
    double position = 0.0;
};

Outcome run_script(const Config& config, bool inspect_reissues = false) {
#ifndef PINEFORGE_V19E_HARVEST
    const std::uint64_t erased_before = source::detail::retired_rows_erased();
#endif
    ScriptHost host(config);
    host.inspect_reissues = inspect_reissues;
    const std::vector<Bar> bars = make_tape(config);
    if (config.magnifier) {
        host.run(bars.data(), static_cast<int>(bars.size()), "", "", true, 4,
                 MagnifierDistribution::ENDPOINTS);
    } else {
        host.run(bars.data(), static_cast<int>(bars.size()));
    }
    Outcome out;
    out.digest = host.finish();
    out.transcript = host.transcript;
    out.repriced = host.repriced;
    out.kept = host.kept;
    out.commands = host.commands;
    out.trades = host.trade_count();
    out.retained = host.retained_rows();
    out.placed = host.placed_rows();
#ifndef PINEFORGE_V19E_HARVEST
    out.erased = source::detail::retired_rows_erased() - erased_before;
#endif
    out.error = host.last_error();
    out.liquidations = std::move(host.liquidations);
    out.stops_by_bar = std::move(host.stops_by_bar);
    out.position = host.live_position_size();
    if (config.family == Family::Revival)
        for (int i = 0; i < out.trades; ++i) out.closed.push_back(host.get_trade(i));
    return out;
}

constexpr int kSeeds = 36;

std::vector<Config> configurations() {
    std::vector<Config> out;
    for (Family family : {Family::Reversals, Family::Brackets, Family::Chains}) {
        for (int seed = 1; seed <= kSeeds; ++seed) {
            Config config;
            config.seed = static_cast<std::uint64_t>(seed) * 104729u
                + static_cast<std::uint64_t>(family);
            config.family = family;
            config.magnifier = seed % 2 == 0;
            config.margin = seed % 3 == 0;
            config.pyramiding = seed % 4 < 2 ? 1 : 2;
            config.process_on_close = seed % 5 == 1;
            config.calc_on_fills = seed % 7 == 3 && !config.magnifier;
            out.push_back(config);
        }
    }
    return out;
}

#ifndef PINEFORGE_V19E_HARVEST
#include "test_adapter_live_state_equivalence_data.hpp"
#endif

} // namespace

#ifndef PINEFORGE_V19E_HARVEST
// Rule 11b: a reissued leg stays on its lot; only changed terms lose priority.
int reissue_binding_main() {
    const auto battery = configurations();
    long commands = 0;
    long trades = 0;
    long repriced = 0, kept = 0;
    int carrying_configurations = 0;
    for (const Config& config : battery) {
        const Outcome carried = run_script(config, true);
        if (carried.repriced) ++carrying_configurations;
        commands += carried.commands;
        trades += carried.trades;
        repriced += carried.repriced;
        kept += carried.kept;
    }
    CHECK(carrying_configurations > 10);
    CHECK(kept > 0 && trades > 0);
    std::printf("test_adapter_reissue_binding: %zu configurations, %ld commands, %ld trades; "
                "%ld places kept, %ld replaced in %d configurations; %d checks, %d failures\n",
                battery.size(), commands, trades, kept, repriced, carrying_configurations,
                checks, failures);
    return failures == 0 ? 0 : 1;
}
#endif

#ifndef PINEFORGE_V19E_HARVEST
// Compare the full transcripts with and without retention. A liquidation
// is an applied fill. Its trade must precede any stop it brings back.
int margin_revival_main() {
    const auto both = [](const Config& config, Outcome& erased, Outcome& kept) {
        erased = run_script(config);
        source::detail::set_retain_retired_rows(true);
        kept = run_script(config);
        source::detail::set_retain_retired_rows(false);
        const bool same = erased.transcript == kept.transcript && erased.digest == kept.digest
            && erased.error == kept.error && erased.trades == kept.trades
            && erased.position == kept.position && erased.liquidations == kept.liquidations;
        if (!same) {
            std::fprintf(stderr, "revival variant=%d seed=%llu: erasing run != retaining run\n",
                         config.variant, static_cast<unsigned long long>(config.seed));
        }
        return same;
    };
    constexpr std::size_t kMarginBar = 8;
    for (int variant = 1; variant <= 6; ++variant) {
        Config config;
        config.family = Family::Revival;
        config.variant = variant;
        Outcome erased;
        Outcome kept;
        CHECK(both(config, erased, kept));
        CHECK(erased.error.empty());
        const bool replaced = variant == 1 || variant == 3;
        const bool standing = variant == 5 || variant == 6;
        const int expected = standing ? 2 : 1;
        // The shortfall divided by the mark buys 482,758,620 whole units.
        constexpr auto cut = 4LL * 482'758'620;
        constexpr double called = cut * order_action::quantity_unit;
        constexpr double remaining = (8'000'000'000LL - cut) * order_action::quantity_unit;
        const ScriptHost::Liquidations expected_call{{kMarginBar, 116.0, called}};
        for (const auto* run : {&erased, &kept}) {
            CHECK(run->liquidations == expected_call);
            CHECK(run->trades == expected);
            CHECK(run->stops_by_bar.size() == 11);
            if (run->trades != expected || run->stops_by_bar.size() != 11) {
                std::fprintf(stderr, "NOT COMPARED: trades %d/%d, bars %zu/11\n",
                             run->trades, expected, run->stops_by_bar.size());
                continue;
            }
            const auto& stops = run->stops_by_bar;
            CHECK(stops[2].empty() && stops[3].empty());
            for (std::size_t bar = 4; bar < kMarginBar; ++bar) {
                const ScriptHost::Stops want = replaced
                    ? ScriptHost::Stops{{125.0 + bar, 80.0}} : ScriptHost::Stops{};
                CHECK(stops[bar] == want);
            }
            const ScriptHost::Stops after = replaced
                ? ScriptHost::Stops{{132.0, remaining}} : ScriptHost::Stops{};
            for (std::size_t bar = kMarginBar; bar < stops.size(); ++bar)
                CHECK(stops[bar] == after);

            const Trade& call = run->closed.front();
            CHECK(!call.is_long && call.entry_id == "S" && call.entry_bar_index == 2);
            CHECK(call.entry_price == 100.0 && call.exit_bar_index == kMarginBar);
            CHECK(call.close_cause == execution::CloseCause::Liquidation);
            CHECK(call.exit_comment == "Margin call" && call.exit_price == 116.0 && call.qty == called);
            CHECK(run->position == (standing ? 0.0 : -remaining));
            if (standing) {
                const Trade& stop = run->closed.back();
                CHECK(!stop.is_long && stop.entry_id == "S" && stop.exit_id == "X");
                CHECK(stop.exit_from_bracket && stop.exit_bar_index == kMarginBar);
                CHECK(stop.exit_price == call.exit_price && stop.qty == remaining);
            }
        }
    }
    constexpr int kRevivalSeeds = 48;
    long margin_calls = 0;
    bool stop_after_call = false;
    long trades = 0;
    for (int seed = 1; seed <= kRevivalSeeds; ++seed) {
        Config config;
        config.family = Family::Revival;
        config.variant = 0;
        config.seed = static_cast<std::uint64_t>(seed) * 7919u;
        config.bars = 240;
        Outcome erased;
        Outcome kept;
        CHECK(both(config, erased, kept));
        CHECK(kept.error.empty());
        CHECK(kept.transcript.size() == static_cast<std::size_t>(config.bars));
        margin_calls += static_cast<long>(kept.liquidations.size());
        trades += kept.trades;
        // The script holds one lot at a time. Match each notification
        // to the trade it closed, including their order within a bar.
        ScriptHost::Liquidations booked;
        const Trade* previous = nullptr;
        for (const auto& trade : kept.closed) {
            if (trade.close_cause == execution::CloseCause::Liquidation)
                booked.emplace_back(trade.exit_bar_index, trade.exit_price, trade.qty);
            if (previous && previous->close_cause == execution::CloseCause::Liquidation
                && previous->entry_incarnation == trade.entry_incarnation
                && trade.exit_from_bracket && trade.exit_id == "X")
                stop_after_call = true;
            previous = &trade;
        }
        CHECK(booked == kept.liquidations);
    }
    CHECK(margin_calls > kRevivalSeeds);
    CHECK(stop_after_call);
    std::printf("test_adapter_margin_revival_erasure: 6 directed runs, %d seeded (%ld trades, "
                "%ld margin calls); %d checks, %d failures\n",
                kRevivalSeeds, trades, margin_calls, checks, failures);
    return failures == 0 ? 0 : 1;
}
#endif

int main(int argc, char** argv) {
#ifndef PINEFORGE_V19E_HARVEST
    if (argc > 1 && std::string(argv[1]) == "--retirement-cursors") {
        placement_visit_checks();
        std::printf("retirement cursors: %d checks, %d failures\n", checks, failures);
        return failures == 0 ? 0 : 1;
    }
    if (argc > 1 && std::string(argv[1]) == "--reissue-binding") return reissue_binding_main();
    if (argc > 1 && std::string(argv[1]) == "--margin-revival") return margin_revival_main();
#else
    (void)argc;
    (void)argv;
#endif
    const auto battery = configurations();
#ifdef PINEFORGE_V19E_HARVEST
    std::printf("constexpr std::uint64_t kTranscriptDigests[] = {\n");
    for (const auto& config : battery) {
        const Outcome base = run_script(config);
        std::printf("    %lluull,  // %s seed %llu, %d trades, %ld commands, %llu rows placed%s%s\n",
                    static_cast<unsigned long long>(base.digest), family_name(config.family),
                    static_cast<unsigned long long>(config.seed), base.trades, base.commands,
                    static_cast<unsigned long long>(base.placed),
                    base.error.empty() ? "" : ", error: ", base.error.c_str());
    }
    std::printf("};\n");
    return 0;
#else
    placement_visit_checks();
    CHECK(std::size(kTranscriptDigests) == battery.size());
    long commands = 0;
    long trades = 0;
    std::uint64_t placed = 0;
    std::size_t retained = 0;
    std::size_t most_retained = 0;
    std::uint64_t erased_total = 0;
    for (std::size_t index = 0; index < battery.size(); ++index) {
        const Config& config = battery[index];
        const Outcome erased = run_script(config);
        source::detail::set_retain_retired_rows(true);
        const std::uint64_t erased_before_retained = source::detail::retired_rows_erased();
        const Outcome retained_run = run_script(config);
        const std::uint64_t erased_while_retained
            = source::detail::retired_rows_erased() - erased_before_retained;
        source::detail::set_retain_retired_rows(false);
        const bool pinned = index < std::size(kTranscriptDigests)
            && erased.digest == kTranscriptDigests[index];
        std::size_t first_difference = erased.transcript.size();
        for (std::size_t bar = 0;
             bar < erased.transcript.size() && bar < retained_run.transcript.size(); ++bar) {
            if (erased.transcript[bar] != retained_run.transcript[bar]) {
                first_difference = bar;
                break;
            }
        }
        const bool same = erased.transcript == retained_run.transcript
            && erased.digest == retained_run.digest && erased.error == retained_run.error;
        if (!pinned || !same) {
            std::fprintf(stderr, "%s seed=%llu magnifier=%d margin=%d pyramiding=%d pooc=%d "
                         "coof=%d: pinned=%d same_as_retained=%d first differing bar=%zu\n",
                         family_name(config.family),
                         static_cast<unsigned long long>(config.seed), config.magnifier ? 1 : 0,
                         config.margin ? 1 : 0, config.pyramiding,
                         config.process_on_close ? 1 : 0, config.calc_on_fills ? 1 : 0,
                         pinned ? 1 : 0, same ? 1 : 0, first_difference);
        }
        CHECK(pinned);
        CHECK(same);
        erased_total += erased.erased;
        commands += erased.commands;
        trades += erased.trades;
        placed += erased.placed;
        retained += erased.retained;
        if (erased.retained > most_retained) most_retained = erased.retained;
        // The switched-off run kept every row it placed, as v3 did.
        CHECK(erased_while_retained == 0);
    }
    const std::uint64_t erased_rows = erased_total;
    // The scripts are not trivial, and the erasure ran: most of what the
    // battery placed was erased, and no run ended holding more than its live
    // bound.
    CHECK(trades > static_cast<long>(battery.size()) * 10);
    CHECK(erased_rows > placed / 2);
    CHECK(most_retained <= 64);
    std::printf("test_adapter_live_state_equivalence: %zu configurations, %ld commands, "
                "%ld trades, %llu rows placed, %llu erased, %zu retained at the end "
                "(most %zu); %d checks, %d failures\n",
                battery.size(), commands, trades, static_cast<unsigned long long>(placed),
                static_cast<unsigned long long>(erased_rows), retained, most_retained,
                checks, failures);
    return failures == 0 ? 0 : 1;
#endif
}
