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

// Same explicit-instantiation access as test_pending_observer_walk.
using Adapter = source::PineExecutionAdapter;
template<class Tag, auto Field> struct Access {
    friend auto member(Tag) { return Field; }
};
struct Legs { friend auto member(Legs); };
struct Indexes { friend auto member(Indexes); };
struct Count { friend auto member(Count); };
struct At { friend auto member(At); };
template struct Access<Legs, &Adapter::pending_bracket_legs_>;
template struct Access<Indexes, &Adapter::projected_pending_indexes_>;
template struct Access<Count, &Adapter::projected_pending_size>;
template struct Access<At, &Adapter::projected_pending_at>;
struct Counts { friend auto member(Counts); };
template struct Access<Counts, &source::BracketRoster::counts_>;

using Visit = std::function<bool(const source::OrderLink::StandingOrder&)>;
template<class A>
auto snapshot_rows(const A& adapter, std::string& out, int)
    -> decltype(adapter.visit_fixture_pending(std::declval<const Visit&>()), std::size_t{}) {
    adapter.visit_fixture_pending([&](const auto& row) {
        out.append(row.id).append(row.comment);
        return true;
    });
    // Row 287: the visitor borrows one current order, retaining no snapshot.
    return std::size_t{0};
}
template<class A>
std::size_t snapshot_rows(const A& adapter, std::string& out, long) {
    const auto rows = adapter.fixture_pending_snapshots();
    for (const auto& row : rows) out.append(row.snapshot.source_id).append(row.snapshot.comment);
    return rows.capacity() * sizeof(typename A::FixturePendingSnapshot);
}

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
    template<class Roster>
    static Roster roster(std::size_t) { return Roster{}; }
    template<class Roster>
    static std::size_t count_bytes(const Roster& roster) {
        return (roster.*member(Counts{})).size() * sizeof(std::uint64_t);
    }
    template<class Roster, class Emit>
    static std::size_t matches(const Roster& roster, const native_order::RequestHandle& key, Emit emit) {
        std::vector<std::size_t> rows;
        roster.append_positions_of(key, rows);
        for (auto row : rows) emit(row);
        return rows.capacity();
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
    template<class Roster>
    static Roster roster(std::size_t bytes) {
        typename Policy::LinkWindows policy;
        policy.roster_window_bytes = bytes;
        return Roster(policy);
    }
    template<class Roster>
    static std::size_t count_bytes(const Roster& roster) {
        return (roster.*member(Counts{})).pool()->usage().resident_bytes;
    }
    template<class Roster, class Emit>
    static std::size_t matches(const Roster& roster, const native_order::RequestHandle& key, Emit emit) {
        std::size_t count = 0;
        roster.visit_positions_of(key, [&](std::size_t row) {
            ++count;
            return emit(row);
        });
        // Row 294: the cursor yields one matching position at a time.
        return count ? 1 : 0;
    }
    template<class A>
    static bool stage(A& adapter, const source::StagedConfiguration& config, std::size_t bytes) {
        typename Policy::LinkWindows policy;
        policy.input_window_bytes = policy.fx_window_bytes = bytes;
        policy.snapshot_window_bytes = bytes;
        adapter.set_staged_configuration(config, policy);
        const auto usage = adapter.staged_cache_bytes();
        // Memory rule: include the ordered index and both rate columns.
        return usage.first <= bytes && usage.second <= bytes;
    }
    static void install(BacktestEngine& host, std::size_t bytes) {
        typename Policy::LinkWindows policy;
        policy.note_window_bytes = policy.order_window_bytes = bytes;
        policy.lot_window_bytes = policy.settlement_window_bytes = bytes;
        policy.snapshot_window_bytes = bytes;
        Policy{}.apply_link(host, policy);
    }
    template<class Run>
    static bool sample(const Run& run, std::size_t bytes, bool& spilled) {
        bool disk = true;
        for (const auto& pool : {run.note_pool, run.order_pool, run.lot_pool, run.settlement_pool}) {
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

bool roster_windows() {
    using Settings = Windows<CacheDefaults>;
    source::OriginRoster origins;
    auto small = Settings::roster<source::BracketRoster>(64);
    auto large = Settings::roster<source::BracketRoster>(1024 * 1024);
    const native_order::RequestHandle target{{}, 1};
    for (std::uint64_t i = 0; i < 512; ++i) {
        const native_order::RequestHandle key{{}, i % 2 ? 1 : i + 2};
        origins.push_back(key);
        small.push_back(key);
        large.push_back(key);
    }
    origins.retire_before(16);
    std::vector<std::size_t> expected;
    origins.append_positions_of(target, expected);
    std::size_t next = 0;
    const auto peak = Settings::matches(origins, target, [&](std::size_t row) {
        if (next == expected.size() || expected[next] != row) return false;
        ++next;
        return true;
    });
    // Row 294: one match per odd position after retirement; one cursor slot.
    if (expected.size() != (512 - 16) / 2 || next != expected.size() || peak > 1) {
        std::cerr << "FAIL matches " << next << '/' << expected.size() << ", cursor slots " << peak << "/1\n";
        return false;
    }
    for (auto* roster : {&small, &large}) {
        roster->settle([](std::uint64_t n) { return n % 4 == 0; });
        roster->remove_all({native_order::RequestHandle{{}, 6}});
    }
    // Row 296: compare counts after settling gaps and deleting a live leg.
    for (std::uint64_t i = 1; i <= 512; ++i)
        if (small.count(i) != large.count(i)) return false;
    // Row 296 and D6: repeated identities keep all occurrences.
    return Settings::count_bytes(small) <= 64 && Settings::count_bytes(large) <= 1024 * 1024
        && small.count(1) == 256 && small.working_tail() == large.working_tail();
}

template<class Roster>
auto pinned(const Roster& roster, int) -> decltype(roster.pinned_bytes()) {
    return roster.pinned_bytes();
}
template<class Roster>
std::size_t pinned(const Roster&, long) {
    // round 1 charged no borrowed handle to the roster window.
    return 0;
}

bool roster_borrows() {
    using Handle = native_order::RequestHandle;
    using Settings = Windows<CacheDefaults>;
    // the book must outgrow the budget, which must fit a pin.
    constexpr std::size_t budget = 2 * sizeof(Handle);
    auto small = Settings::roster<source::BracketRoster>(budget);
    auto large = Settings::roster<source::BracketRoster>(1024 * 1024);
    // a zero allowance cannot fund a separate page.
    auto direct = Settings::roster<source::BracketRoster>(0);
    source::OriginRoster origins;
    std::vector<Handle> reference;
    std::vector<std::size_t> repeated;
    for (std::size_t i = 0; i < 128; ++i) {
        const Handle handle{{"borrow", i % 3}, i % 11};
        small.push_back(handle);
        large.push_back(handle);
        direct.push_back(handle);
        origins.push_back(handle);
        reference.push_back(handle);
        if (handle.incarnation == reference.front().incarnation) repeated.push_back(i);
    }
    // never invalidate the noexcept raw borrows on another read.
    static_assert(noexcept(origins.members()) && noexcept(origins.begin()) && noexcept(origins.rbegin())
                  && noexcept(origins.positions_of(0)) && noexcept(small.working_tail()));
    const auto& members = origins.members();
    const auto* positions = origins.positions_of(reference.front().incarnation);
    const auto& tail = small.working_tail();
    const auto& unbounded = large.working_tail();
    // compare only a complete over-budget roster with duplicates.
    if (tail.size() * sizeof(Handle) <= budget || tail.size() != unbounded.size()
        || direct.size() != unbounded.size() || members.size() != reference.size()
        || !positions || positions->size() != repeated.size()) {
        std::cerr << "NOT COMPARED: tail " << tail.size() << '/' << unbounded.size()
                  << " bytes " << tail.size() * sizeof(Handle) << '/' << budget
                  << " direct " << direct.size() << '/' << unbounded.size()
                  << " origins " << members.size() << '/' << reference.size()
                  << " matches " << (positions ? positions->size() : 0) << '/' << repeated.size() << '\n';
        return false;
    }
    const auto index = Settings::count_bytes(small);
    const auto charge = [&](std::size_t want) {
        const auto actual = pinned(small, 0);
        // charge the actual pin and the existing cache together.
        if (actual == want && index + want <= budget) return true;
        std::cerr << "FAIL pinned bytes " << actual << '/' << want
                  << ", index plus required pin " << index + want << '/' << budget << '\n';
        return false;
    };
    {
        auto first = small.begin();
        // do not materialize a handle until a reader asks.
        if (!charge(0)) return false;
        const auto& held = *first;
        // a single borrowed handle occupies one charged slot.
        if (!(held == unbounded.front()) || !charge(sizeof(Handle))) return false;
        auto copy = first;
        ++first;
        // the copy keeps the first pin live across another read.
        if (!(*first == unbounded[1]) || !(held == *copy) || !(held == unbounded.front())
            || !charge(sizeof(Handle))) return false;
    }
    // leaving the borrow releases the pin, including iterator copies.
    if (!charge(0)) return false;
    auto it = small.begin();
    auto raw = direct.begin();
    for (const auto& expected : unbounded) {
        // same order and complete handles for every borrow.
        if (it == small.end() || !(*it == expected) || !charge(sizeof(Handle))) return false;
        // an unfunded reader uses the owning image without a pin.
        if (raw == direct.end() || !(*raw == expected) || pinned(direct, 0) != 0) return false;
        ++it;
        ++raw;
        // advancing past a handle ends that borrow.
        if (!charge(0)) return false;
    }
    // no pin may evict the outstanding owning references or lists.
    return it == small.end() && raw == direct.end() && tail == unbounded && members == reference
        && origins.positions_of(reference.back().incarnation) && *positions == repeated
        && &origins[origins.base()] == &members.front() && &origins.back() == &*origins.rbegin();
}

// Round two accounts for the count index and iterator only. Keep the
// workload compilable there and read its actual index allocation.
template<class Policy, class Origin = source::OriginRoster, class = void>
struct OwningRosters {
    static bool check() {
        Origin origins;
        auto brackets = Windows<Policy>::template roster<source::BracketRoster>(64);
        for (std::size_t i = 0; i < 128; ++i) {
            origins.push_back({{}, i % 8});
            brackets.push_back({{}, i % 8});
        }
        const auto charged = Windows<Policy>::count_bytes(brackets);
        const auto handles = origins.members().size() + brackets.working_tail().size();
        // both owning handle vectors alone must be in the charge.
        if (charged >= handles * sizeof(native_order::RequestHandle)) return true;
        std::cerr << "FAIL owning roster bytes: charged " << charged << ", minimum "
                  << handles * sizeof(native_order::RequestHandle) << '\n';
        return false;
    }
};

template<class Policy, class Origin>
struct OwningRosters<Policy, Origin, std::void_t<decltype(
        std::declval<typename Policy::LinkWindows>().roster_budget())>> {
    static bool check() {
        using Handle = native_order::RequestHandle;
        typename Policy::LinkWindows policy;
        policy.roster_window_bytes = 64;
        const auto budget = policy.roster_budget();
        std::size_t peak = 0;
        {
            Origin origins(policy);
            source::BracketRoster brackets(policy);
            for (std::size_t i = 0; i < 128; ++i) {
                origins.push_back({{}, i % 8});
                brackets.push_back({{}, i % 8});
            }
            std::size_t positions = 0;
            for (std::uint64_t i = 0; i < 8; ++i) {
                const auto* list = origins.positions_of(i);
                // every duplicate-bearing list must be present.
                if (!list || list->size() != 16) {
                    std::cerr << "NOT COMPARED: positions " << (list ? list->size() : 0) << "/16\n";
                    return false;
                }
                positions += list->capacity() * sizeof(std::size_t);
            }
            const auto items = origins.members().capacity() * sizeof(Handle);
            const auto tail = brackets.working_tail().capacity() * sizeof(Handle);
            const auto cache = Windows<Policy>::count_bytes(brackets);
            // charge vector capacities plus actual map nodes and buckets.
            const auto minimum = items + tail + positions + 8 * sizeof(std::vector<std::size_t>) + cache;
            peak = budget->peak_bytes;
            // these four owners are simultaneous, even above the allowance.
            if (budget->current_bytes < minimum || peak < budget->current_bytes
                || budget->available_bytes() != 0) {
                std::cerr << "FAIL roster current/peak " << budget->current_bytes << '/'
                          << peak << ", required at least " << minimum << '\n';
                return false;
            }
            const auto all = budget->current_bytes;
            origins.retire_before(126);
            // compacting the retained suffix frees storage before destruction.
            if (budget->current_bytes >= all || budget->current_bytes <= tail + cache) return false;
            origins.retire_before(origins.size());
            // retiring the entire origin roster leaves just the tail and cache.
            if (budget->current_bytes != tail + cache) return false;
            brackets.settle([](std::uint64_t) { return true; });
            // only still-allocated capacity remains chargeable.
            if (budget->current_bytes != brackets.working_tail().capacity() * sizeof(Handle) + cache)
                return false;
        }
        // destruction releases current bytes; the peak remains observable.
        return budget->current_bytes == 0 && budget->peak_bytes == peak
            && budget->available_bytes() == policy.roster_window_bytes;
    }
};

bool roster_owning_bytes() {
    return OwningRosters<CacheDefaults>::check();
}

bool projection_windows() {
    std::string expected;
    // Rows 288-290: the first slot of each exit pair survives.
    constexpr int groups = 64;
    for (const auto bytes : {1024u * 1024u, 32u}) {
        Adapter adapter;
        if (!Windows<CacheDefaults>::stage(adapter, {}, bytes)) return false;
        auto& legs = adapter.*member(Legs{});
        for (int pass = 0; pass < 2; ++pass) {
            for (int i = 0; i < groups; ++i) {
                auto& leg = legs.emplace_back().snapshot;
                leg.source_id = "exit-" + std::to_string(i);
                leg.family = pass ? source::PineOrderFamily::ExitStop : source::PineOrderFamily::ExitLimit;
            }
        }
        const auto count = (adapter.*member(Count{}))();
        // Row 290: the two passes represent the same set of groups.
        if (count != groups) {
            std::cerr << "NOT COMPARED: exit groups " << count << '/' << groups << '\n';
            return false;
        }
        std::string actual;
        for (int i = 0; i < count; ++i) {
            const source::PlacementSnapshot* row = nullptr;
            native_order::RequestHandle handle;
            // Rows 288-290: every projected index must resolve.
            if (!(adapter.*member(At{}))(i, row, handle) || !row) {
                std::cerr << "NOT COMPARED: missing projected index " << i << " of " << count << '\n';
                return false;
            }
            actual += row->source_id + ":" + std::to_string(static_cast<int>(row->family)) + ";";
        }
        const auto resident = (adapter.*member(Indexes{})).capacity() * sizeof(int);
        // Memory rule and D6: exact scans and indexed reads expose the same rows.
        if (resident > bytes || (!expected.empty() && actual != expected)) {
            std::cerr << "FAIL projected bytes " << resident << '/' << bytes << " or row mismatch\n";
            return false;
        }
        expected = std::move(actual);
    }
    return true;
}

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
        // Row 287/D4: bound the visitor and compare it with the owning export.
        if (budget < sizeof(Adapter::FixturePendingSnapshot))
            bounded &= snapshot_rows(adapter_, snapshots, 0) <= budget;
        else
            snapshot_rows(adapter_, snapshots, 0L);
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
    const bool projected = projection_windows();
    const bool rosters = roster_windows();
    const bool borrows = roster_borrows();
    const bool owning = roster_owning_bytes();
    return link && staged && projected && rosters && borrows && owning ? 0 : 1;
}
