// SPDX-License-Identifier: Apache-2.0
// A close with none of its lots open makes no order, and neither does an entry
// when the position has all its openings. The first such call gives its words
// their numbers. A later one takes no memory but for the copy of its name.
// Beside it random scripts send these calls the whole way, and every state has
// to be the same.
#include <pineforge/source/pine_strategy_host.hpp>

#include "../src/source/order_link_run.hpp"
#include "global_allocation_replacement.hpp"

#include <orders/closes.hpp>
#include <orders/entries.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <random>
#include <string>
#include <tuple>
#include <vector>

namespace pineforge::source {
struct OrderLinkTest {
    using Note = OrderLink::Run::Note;

    static bool waits(OrderLink& link, const std::string& id) {
        return link.run_->machine.waiting_place(id) != 0;
    }
    static bool open(const OrderLink& link, const std::string& entry) {
        const auto& lots = link.run_->machine.lots();
        return std::any_of(lots.begin(), lots.end(),
                           [&](const auto& lot) { return entry.empty() || lot.id == entry; });
    }
    // Has the position all its openings on this side, and does no order wait under this name?
    static bool full(OrderLink& link, const std::string& id, bool up) {
        const auto& run = *link.run_;
        return run.machine.projected() * (up ? 1 : -1) > 0 && !waits(link, id)
            && run.machine.book().size() >= run.settings.entries;
    }
    // Every close went this way before the link looked for its lots.
    static void close(OrderLink& link, bool all, const pine::orders::CloseCall& call, bool written,
                      const std::string& comment) {
        auto& run = *link.run_;
        auto event = written ? pine::orders::close_event(call) : pine::orders::close_all_event(call);
        event.text = run.text(comment);
        event.ref = run.note(all ? Note::CloseAll : Note::Close, call.entry_id, comment);
        pine::orders::send_close(run.machine, run.settings, call, event);
    }
    // And every entry this way before it looked at the openings.
    static void enter(OrderLink& link, const pine::orders::OrderCall& call, const std::string& comment) {
        using Why = order_machine::Outcome::Why;
        auto& run = *link.run_;
        const auto source = std::isfinite(call.qty) ? PF_FILL_QTY_PARTITION_EXPLICIT
            : run.settings.size_kind == pine::orders::SizeKind::Units ? PF_FILL_QTY_PARTITION_AT_FILL
                                                                      : PF_FILL_QTY_PARTITION_FROZEN_PLACEMENT;
        const auto size = pine::orders::entry_size(run.machine, run.settings, run.moment(), call);
        pine::orders::place_entry(run.machine, run.settings, call, size,
                                  pine::orders::position_limit(run.settings),
                                  [&](pine::orders::Sender& event, Why why, double) {
            if (why == Why::UnrepresentableQuantity) return;
            event.text = run.text(comment);
            event.ref = run.note(Note::Entry, call.id, comment, source);
        });
    }
};
} // namespace pineforge::source

namespace {
using namespace pineforge;
using source::OrderLinkTest;
constexpr double none = std::numeric_limits<double>::quiet_NaN();

struct Script : source::PineStrategyHost {
    void declare(const source::PineStrategyConfig& config) {
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(0.25);
        set_broker_state_hash_recording(true);
    }
};

struct Quiet final : Script {
    const std::string name = "The only entry that this position ever takes";
    std::size_t closes = 0, entries = 0, sent = 0, waited = 0;

    Quiet() { declare({}); }
    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 1) {
            strategy_entry("Waiting", true, 1); // no bar reaches this price
            strategy_entry(name, true);
        }
        auto before = global_allocation::allocations;
        strategy_close("Waiting", "why", 2, 50, true, 3);
        strategy_close("Unknown");
        if (bar < 2) strategy_close_all("why"); // the market entry of this bar has no lot yet
        if (bar) closes += global_allocation::allocations - before;
        if (bar < 2) return;
        waited += OrderLinkTest::waits(link_, "Waiting");
        before = global_allocation::allocations;
        strategy_entry(name, true);
        if (bar == 2) return;
        entries += global_allocation::allocations - before;
        ++sent;
    }
};

struct Random final : Script {
    std::mt19937 random;
    const bool whole_way;
    int empty = 0, full = 0;

    bool in(unsigned percent) { return random() % 100 < percent; }
    std::string name(bool up) { return (up ? "L" : "S") + std::to_string(random() % 3); }

    Random(unsigned seed, bool whole) : random(seed), whole_way(whole) {
        source::PineStrategyConfig config;
        config.pyramiding = 1 + static_cast<int>(random() % 3);
        config.process_orders_on_close = in(50);
        config.close_entries_rule_any = in(50);
        if (in(40)) {
            config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
            config.default_qty_value = 20;
        }
        declare(config);
    }
    void enter(double close) {
        const bool up = in(50);
        const auto id = name(up);
        const std::string comment = in(50) ? "" : "why";
        const double limit = in(50) ? none : close + (up ? -1 : 1);
        // The account has no money for the second size, but the book counts it in the unit that
        // it has. A larger size makes the unit grow, and only on the way of the test.
        const double qty = in(60) ? none : in(80) ? 2 : 5e10;
        const bool idle = OrderLinkTest::full(link_, id, up);
        full += idle;
        if (whole_way && idle)
            OrderLinkTest::enter(link_, {id, up ? order_machine::Side::Buy : order_machine::Side::Sell, qty, limit},
                                 comment);
        else strategy_entry(id, up, limit, none, qty, comment);
    }
    void close(bool all) {
        const std::string entry = all || in(10) ? "" : name(in(50));
        const std::string comment = in(50) ? "" : "why";
        const bool open = OrderLinkTest::open(link_, entry), now = in(30);
        const std::uint64_t site = all ? 0 : random() % 4;
        // Without a lot such a call checks no size, so any number can stand in it.
        const double qty = all || in(60) ? none : open ? 1 : in(50) ? -1 : 1e300;
        const double percent = all || in(60) ? none : open ? 50 : in(50) ? 250 : 0;
        empty += !open;
        if (whole_way && !open)
            OrderLinkTest::close(link_, all, {entry, site ? site - 1 : 0, qty, percent, now},
                                 site || !entry.empty(), comment);
        else if (all) strategy_close_all(comment, now);
        else strategy_close(entry, comment, qty, percent, now, site);
    }
    void on_source_bar(const Bar& bar) override {
        if (in(40)) enter(bar.close);
        if (in(20)) enter(bar.close);
        if (in(20)) close(false);
        if (in(40)) strategy_exit("X", name(in(50)), none, none, 8, 4);
        if (in(20)) close(false);
        if (in(5)) strategy_cancel(in(50) ? "Close position order" : name(in(50)));
        if (in(5)) close(true);
    }
};

struct Shown {
    std::vector<std::uint64_t> states;
    int trades = 0;
    std::string error;
    bool operator==(const Shown& other) const {
        return std::tie(states, trades, error) == std::tie(other.states, other.trades, other.error);
    }
};

Shown play(Script& script, unsigned seed, int count) {
    std::mt19937 random(seed);
    std::vector<Bar> bars;
    double at = 100;
    for (int i = 0; i < count; ++i) {
        const double open = at, close = std::max(20., at + 0.25 * (static_cast<double>(random() % 17) - 8));
        bars.push_back({open, std::max(open, close) + 0.5, std::min(open, close) - 0.5, close, 1,
                        1704067200000LL + 60000LL * i});
        at = close;
    }
    script.run(bars.data(), count);
    ReportC report{};
    script.fill_report(&report);
    Shown shown{{report.broker_state_hash, report.broker_state_hash + report.broker_state_hash_len},
                report.trades_len, script.last_error()};
    BacktestEngine::free_report(&report);
    return shown;
}
} // namespace

int main() {
    constexpr int bars = 200;
    int failed = 0;
    Quiet quiet;
    const auto calm = play(quiet, 0, bars);
    // The one block of an entry holds the copy of its long name.
    if (quiet.closes || quiet.entries != quiet.sent || quiet.sent != bars - 3 || quiet.waited != bars - 2
        || !calm.error.empty() || calm.states.size() != bars) {
        ++failed;
        std::cerr << "FAIL: closes with nothing open took " << quiet.closes << "/0 blocks after the first bar, "
                  << quiet.sent << '/' << bars - 3 << " entries without an opening " << quiet.entries << '/'
                  << quiet.sent << ", an order waited on " << quiet.waited << '/' << bars - 2 << " bars, states "
                  << calm.states.size() << '/' << bars << " error '" << calm.error << "'\n";
    }
    int empty = 0, full = 0, trades = 0;
    for (unsigned seed = 1; seed <= 60; ++seed) {
        Random now(seed, false), before(seed, true);
        const auto shown = play(now, seed, bars), expected = play(before, seed, bars);
        empty += now.empty;
        full += now.full;
        trades += shown.trades;
        if (shown == expected && shown.states.size() == bars && shown.error.empty()) continue;
        ++failed;
        const auto differ = std::mismatch(shown.states.begin(), shown.states.end(), expected.states.begin(),
                                          expected.states.end()).first - shown.states.begin();
        std::cerr << "FAIL: script " << seed << " differs from the whole way at bar " << differ << " of "
                  << shown.states.size() << '/' << expected.states.size() << ", trades " << shown.trades << '/'
                  << expected.trades << ", errors '" << shown.error << "'/'" << expected.error << "'\n";
    }
    std::cout << empty << " closes with nothing open, " << full << " entries without an opening and "
              << trades << " trades in 60 scripts\n";
    if (empty < 1000 || full < 500 || trades < 300) {
        ++failed;
        std::cerr << "FAIL: too few of these calls, or too few trades\n";
    }
    return failed ? 1 : 0;
}
