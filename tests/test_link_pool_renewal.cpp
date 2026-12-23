// SPDX-License-Identifier: Apache-2.0
// Beside the order tables a run has two more pools whose rows change on every bar. The one for the
// orders that were accepted and still wait writes its rows anew from time to time, too. The other
// has the cuts of the trades and the position behind each fill until they are in the trade list,
// and the next ones take their room. So each keeps one size however many bars a run has, and
// nothing else changes: no trade and no state hash.
#include "../src/source/order_link_run.hpp"
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

namespace pineforge::source {
struct OrderLinkTest {
    static const auto& run(const OrderLink& link) { return *link.run_; }
};
} // namespace pineforge::source

namespace {
using namespace pineforge;
namespace no = native_order;
namespace store = order_machine::storage;
using order_machine::Ticket;
using source::memlink_a::Accepted;
using source::memlink_a::Activations;

void require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

constexpr int bar_count = 2000;
constexpr int waiting_count = 10;
constexpr std::size_t small = 16 * 1024;
constexpr std::size_t whole_run = std::size_t{1} << 30; // no run here fills it, so no row moves
constexpr double absent = std::numeric_limits<double>::quiet_NaN();
const std::string way_out = "the way out of all lots " + std::string(300, 'x');

// Where a pool ends, at each look.
struct Ends {
    std::uint64_t last = 0, first_quarter = 0, later = 0, added = 0, most_added = 0;
    void look(std::uint64_t end, int bar) {
        if (end > last) {
            added += end - last;
            most_added = std::max(most_added, end - last);
        }
        last = end;
        auto& most = bar < bar_count / 4 ? first_quarter : later;
        most = std::max(most, end);
    }
};

// Ten entries wait for the whole run, each with an exit that moves on every bar. Two more open a
// lot each on every bar, and one exit for all lots closes both at one price.
struct Calls final : source::PineStrategyHost {
    Ends accepted, settled;

    explicit Calls(std::size_t window) {
        source::PineStrategyConfig config;
        config.initial_capital = 1e9;
        config.margin_long = config.margin_short = 0;
        config.pyramiding = 20;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1);
        set_broker_state_hash_recording(true);
        CacheDefaults::LinkWindows windows;
        windows.order_window_bytes = windows.settlement_window_bytes = window;
        CacheDefaults{}.apply_link(*this, windows);
    }
    void look() {
        // Nothing is allocated: this is where the next row goes.
        const auto& run = source::OrderLinkTest::run(link_);
        accepted.look(run.order_pool->allocate(0), pine_bar_index());
        settled.look(run.settlement_pool->allocate(0), pine_bar_index());
    }
    void on_source_bar(const Bar&) override {
        look();
        const int bar = pine_bar_index();
        for (int k = 0; k < waiting_count; ++k) {
            const auto name = "waits " + std::to_string(k);
            if (!bar) strategy_entry(name, true, absent, 200 + k, 1);
            strategy_exit("the way out of " + name, name, 300 + bar % 5, 50);
        }
        strategy_entry("one", true, absent, absent, 1);
        strategy_entry("two", true, absent, absent, 1);
        strategy_exit(way_out, "", 105 + bar % 3, absent);
        look();
    }
};

void play(Calls& calls) {
    std::vector<Bar> bars;
    for (int i = 0; i < bar_count; ++i) bars.push_back({100, 110, 95, 100, 1, (i + 1) * 60000LL});
    calls.run(bars.data(), bar_count, "1", "1", false);
    require(calls.last_error().empty(), "NOT COMPARED: " + calls.last_error());
    require(calls.trade_count() == 2 * (bar_count - 1),
            "NOT COMPARED: " + std::to_string(calls.trade_count()) + " trades, two for each bar but the first expected");
}

void sizes() {
    Calls calls(small);
    play(calls);
    const auto show = [](const std::string& what, const Ends& ends) {
        std::cout << "the pool of " << what << ": " << ends.added << " bytes added in " << bar_count
                  << " bars, it ends at " << ends.first_quarter << " at most in the first quarter and at "
                  << ends.later << " later" << std::endl;
    };
    show("accepted orders", calls.accepted);
    show("cuts", calls.settled);
    require(calls.accepted.added > std::uint64_t{400} * bar_count, "NOT COMPARED: the bars add too little");
    // It is written anew at the first calculation beyond one size, which is the same from the
    // second time on.
    require(calls.accepted.later <= calls.accepted.first_quarter + calls.accepted.most_added,
            "FAIL: the pool of accepted orders grows with the bars");
    // expectation corrected: more than 400 bytes for each bar -> the room of the first bars, because
    // nothing else than the page says stands here (docs/pages/memory-management.md, settlement_window_bytes).
    require(calls.settled.added, "NOT COMPARED: no cut has stood in its pool");
    require(calls.settled.added == calls.settled.first_quarter && calls.settled.later == calls.settled.first_quarter,
            "FAIL: the pool of the cuts grows with the bars");
}

struct Report final : ReportC {
    explicit Report(const Calls& calls) : ReportC{} { calls.fill_report(this); }
    ~Report() { BacktestEngine::free_report(this); }
};

void same() {
    Calls moved(small), whole(whole_run);
    play(moved);
    play(whole);
    require(moved.accepted.last < whole.accepted.last / 10,
            "FAIL: the rows have not moved: the pool ends at " + std::to_string(moved.accepted.last) + ", and at "
                + std::to_string(whole.accepted.last) + " where they never move");
    for (int i = 0; i < whole.trade_count(); ++i) {
        const auto a = moved.get_trade(i), b = whole.get_trade(i);
        require(a.entry_id == b.entry_id && a.exit_id == b.exit_id && a.entry_time == b.entry_time
                    && a.exit_time == b.exit_time && a.entry_price == b.entry_price && a.exit_price == b.exit_price
                    && a.qty == b.qty && a.pnl == b.pnl && a.max_runup == b.max_runup
                    && a.max_drawdown == b.max_drawdown && a.entry_incarnation == b.entry_incarnation,
                "FAIL: trade " + std::to_string(i) + " is another one than where the rows never move");
    }
    const Report a(moved), b(whole);
    require(a.broker_state_hash && b.broker_state_hash && a.broker_state_hash_len == bar_count
                && b.broker_state_hash_len == bar_count,
            "NOT COMPARED: a state hash for each bar expected");
    for (int i = 0; i < bar_count; ++i)
        require(a.broker_state_hash[i] == b.broker_state_hash[i],
                "FAIL: another state after bar " + std::to_string(i) + " than where the rows never move");
}

// Everything that a table says about its places.
std::string words(const Accepted& table) {
    std::string told;
    for (Ticket place = 1; place <= 60; ++place) {
        if (!table.count(place)) continue;
        told += std::to_string(place) + " is " + std::to_string(table.incarnation(place)) + " with "
            + std::to_string(table.placed_units(place).value_or(0));
        if (const auto leg = table.child(place, [](const auto& row) { return row.definition({}, {}); }))
            told += " at " + std::to_string(std::get<no::Limit>(leg->request.trigger).price) + " of "
                + std::to_string(std::get<no::WaitForApplied>(leg->request.owner).parent.incarnation);
        told += '\n';
    }
    return told;
}

// The starts that wait for this opening, in their order. Reading ends their wait.
std::string starts_of(Activations& starts, Ticket opening) {
    std::string told;
    starts.deliver(opening, [&](const no::ActivatedEvent& event) {
        told += event.definition->request.label + " at " + std::to_string(event.reached_price) + '\n';
    });
    return told;
}

// The tables go over into another pool as copies. They read there as before.
void copies() {
    auto pool = store::make_pool(small);
    const auto workspace = store::make_pool(small);

    Accepted table(pool);
    for (Ticket place = 1; place <= 40; ++place) {
        Accepted::Record row;
        row.place = place;
        row.incarnation = 100 + place;
        row.trigger = no::Limit{double(place)};
        if (place % 2) row.signed_units = double(place);
        else {
            row.parent = 99 + place;
            row.cover = 7;
            row.index = place;
        }
        table.set(row);
    }
    table.requeue(3, 50); // its old place is a hole in the index
    Activations starts(pool);
    for (Ticket opening : {11, 12})
        for (double price : {101., 102.}) {
            auto definition = std::make_shared<no::RequestDefinition>();
            definition->request.label = "a start for " + std::to_string(opening);
            starts.add(opening, {0, definition, no::ActivationKind::StopLimit, no::StopLimitPending{},
                                 no::StopLimitLive{}, price, {}});
        }

    const auto before = words(table);
    require(std::count(before.begin(), before.end(), '\n') == 40, "NOT COMPARED: 40 places expected\n" + before);

    store::renew(pool, workspace, [&](const store::Shared& to) {
        store::move_to(table, to);
        store::move_to(starts, to);
        pool = to;
    });
    require(words(table) == before, "FAIL: the moved table reads otherwise than before\n" + words(table));

    for (Ticket opening : {11, 12}) {
        const auto name = "a start for " + std::to_string(opening);
        const auto expected = name + " at 101.000000\n" + name + " at 102.000000\n";
        const auto told = starts_of(starts, opening);
        require(told == expected, "FAIL: other starts for opening " + std::to_string(opening) + "\n" + told);
    }
}
} // namespace

int main(int argc, char** argv) try {
    const std::string row = argc == 2 ? argv[1] : "";
    if (row == "sizes") sizes();
    else if (row == "same") same();
    else if (row == "copies") copies();
    else {
        std::cerr << "usage: test_link_pool_renewal sizes|same|copies\n";
        return 2;
    }
    std::cout << "PASS " << row << '\n';
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
