#include <pineforge/source/pine_strategy_host.hpp>

#include "waiting_exit_fixture.hpp"
#include "order_link_replay.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

namespace {
using namespace pineforge;
namespace no = native_order;
constexpr double na = std::numeric_limits<double>::quiet_NaN();
constexpr int flip = 6, close_bar = flip + 6, bars = close_bar + 2;
constexpr std::int64_t start = 1704067200000LL, period = 15 * 60000;

std::array<Bar, bars> prices() {
    std::array<Bar, bars> tape{};
    for (int i = 0; i < bars; ++i)
        tape[i] = {100, 101, 99, 100, 1000, start + i * period};
    tape[2] = {99, 102, 98, 101, 1000, tape[2].timestamp};
    tape[flip] = {103, 105, 97, 100, 1000, tape[flip].timestamp};
    for (int i = flip + 1; i < close_bar; ++i)
        tape[i] = {100, 112, 88, 100, 1000, tape[i].timestamp};
    tape[8] = {100, 115, 85, 100, 1000, tape[8].timestamp};
    tape[close_bar] = {87, 101, 86, 99, 1000, tape[close_bar].timestamp};
    return tape;
}

struct Checks {
    std::string name;
    bool ok = true;
    template<class A, class B>
    void equal(const std::string& field, const A& actual, const B& expected) {
        if (actual == expected) return;
        std::cerr << "FAIL " << name << ": " << field << " expected " << expected
                  << ", got " << actual << '\n';
        ok = false;
    }
};

void need(bool value, const char* reason) {
    if (!value) throw std::runtime_error(reason);
}

enum class Route { Attached, Held, Distinct, Fifo, Reissue, Replaced, ReplacedTwice, ReplacedDistinct,
                   ReplacedZero, ReplacedReissue, TwoLots, EndedStop, ReplacedFifo };
struct Book {
    int guards = 0, parents = 0;
    std::string from;
    double limit = na, stop = na;
};
struct Fill {
    std::string id;
    int bar;
    double price, closed, opened;
    bool at_open;
};

class Host final : public source::PineStrategyHost {
public:
    Host(Route route, int side, int cap)
        : route(route), side(side),
          next_id(route == Route::Distinct || route == Route::ReplacedDistinct ? "Other" : "Entry") {
        source::PineStrategyConfig config;
        config.close_entries_rule_any = route != Route::Fifo && route != Route::ReplacedFifo;
        config.pyramiding = cap;
        config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.25);
        set_syminfo_metadata("qty_step", 1);
        fixture_retain_all_events();
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        need(i == seen++, "missing or repeated chart bar");
        positions.at(i) = live_position_size();
        books.at(i) = book();
        if (i == 0 && replaces_entry()) {
            strategy_entry("Entry", side < 0, 100 + side * 6, na, 5);
            strategy_exit("Guard", "Entry", old_limit(), old_stop());
            if (route == Route::TwoLots) strategy_entry("First", side < 0, na, na, 2);
        }
        if (i == 1) {
            if (replaces_entry()) {
                need(books[i].parents == 1 && books[i].guards == 1
                     && books[i].limit == old_limit() && books[i].stop == old_stop(),
                     "missing unfilled parent and its bracket before replacement");
            }
            if (route == Route::ReplacedTwice)
                strategy_entry("Entry", side < 0, 100 + side * 7, na, 5);
            strategy_entry("Entry", side < 0, na, na, 5);
        }
        if (!replaces_entry() && i == (route == Route::Held ? 3 : 1))
            strategy_exit("Guard", "Entry", 100 - side * 10, 100 + side * 10);
        if (i == flip - 1) {
            if (route == Route::TwoLots) {
                const auto lots = native_open_lots(100);
                need(lots.size() == 2 && lots[0].entry_label == "First" && lots[0].signed_units == -side * 2
                     && lots[1].entry_label == "Entry"
                     && lots[1].signed_units == -side * 5, "missing both lots before reversal");
            }
            if (route == Route::EndedStop) {
                strategy_cancel("Guard");
                need(book().guards == 0, "both legs must leave on cancellation");
            }
            strategy_entry(next_id, side > 0, na, na, 3);
        }
        if (i == flip && reissues())
            strategy_exit("Guard", next_id, 100 + side * 14, 100 - side * 20);
        if (i == close_bar - 1) strategy_close(next_id);
    }

    void compare(Checks& c) const {
        need(last_run_status() == 0 && last_error().empty() && seen == bars, "incomplete run");
        const auto& before = books[flip - 1];
        const bool two = route == Route::TwoLots;
        const int opener = two ? 1 : 0;
        const int held = two ? 7 : 5;
        // expectation corrected: 2 -> 1, because both resting prices belong to Entry's one exit.
        need(positions[flip - 1] == -side * held && before.guards == 1
             && before.from == "Entry"
             && before.limit == old_limit() && before.stop == old_stop(),
             "the original lots and their two resting bracket legs are required");
        need(fills.size() >= std::size_t(opener + 2) && fills[opener].id == "Entry" && fills[opener + 1].id == next_id
             && fills[opener + 1].closed > 0 && fills[opener + 1].opened * side > 0 && saw_reversal,
             "no opening followed by an applied reversal of the original lot");
        need(!replaces_entry() || replacement_filled, "the market fill did not replace the resting entry");
        const bool reissue = reissues();
        const int end = reissue ? 8 : close_bar;
        const double end_price = reissue ? 100 + side * 14 : 87;
        // strategy.close(next_id) closed the lot unless strategy.exit("Guard") filled.
        const std::string end_id = reissue ? "Guard" : "Close entry(s) order " + next_id;
        const auto fill = [&](int index, const std::string& id, int bar, double price,
                              double closed, double opened, bool at_open) {
            const auto& f = fills.at(index);
            const auto key = "fill " + std::to_string(index + 1) + " ";
            c.equal(key + "id", f.id, id);
            c.equal(key + "bar", f.bar, bar);
            c.equal(key + "price", f.price, price);
            c.equal(key + "closed units", f.closed, closed);
            c.equal(key + "signed opened units", f.opened, opened);
            c.equal(key + "at open", f.at_open, at_open);
        };
        if (two) fill(0, "First", 1, 100, 0, -side * 2, true);
        fill(opener, "Entry", 2, 99, 0, -side * 5, true);
        fill(opener + 1, next_id, flip, 103, held, side * 3, true);
        c.equal("applied fills", fills.size(), std::size_t(opener + 3));
        if (fills.size() >= std::size_t(opener + 3))
            fill(opener + 2, reissue ? "Guard" : "Close entry(s) order strategy.close_0",
                 end, end_price, 3, 0, !reissue);
        for (int i = 0; i < bars; ++i) {
            const std::string key = "bar " + std::to_string(i) + " ";
            const double units = i < 2 ? (two && i == 1 ? -side * 2 : 0)
                : i >= end ? 0 : i < flip ? -side * held : side * 3;
            c.equal(key + "signed position", positions[i], units);
            if (i < flip) continue;
            const bool fresh = reissue && i > flip && i < end;
            // expectation corrected: 2 -> 1, because the reissued guard also has one row.
            c.equal(key + "guard rows", books[i].guards, fresh ? 1 : 0);
            if (fresh) {
                c.equal(key + "new owner", books[i].from, next_id);
                c.equal(key + "new limit", books[i].limit, 100 + side * 14);
                c.equal(key + "new stop", books[i].stop, 100 - side * 20);
            }
        }
        c.equal("closed trades", closed_trade_count(), two ? 3U : 2U);
        const auto trade = [&](int index, const std::string& entry, const std::string& exit,
                               bool is_long, double qty, int from, int to, double entry_price,
                               double exit_price, bool bracket) {
            if (static_cast<std::size_t>(index) >= closed_trade_count()) return;
            const Trade t = get_trade(index);
            const auto key = "trade " + std::to_string(index + 1) + " ";
            c.equal(key + "entry", t.entry_id, entry);
            c.equal(key + "exit", t.exit_id, exit);
            c.equal(key + "long", t.is_long, is_long);
            c.equal(key + "quantity", t.qty, qty);
            c.equal(key + "entry time", t.entry_time, start + from * period);
            c.equal(key + "exit time", t.exit_time, start + to * period);
            c.equal(key + "entry price", t.entry_price, entry_price);
            c.equal(key + "exit price", t.exit_price, exit_price);
            c.equal(key + "bracket exit", t.exit_from_bracket, bracket);
        };
        if (two) trade(0, "First", next_id, side < 0, 2, 1, flip, 100, 103, false);
        trade(opener, "Entry", next_id, side < 0, 5, 2, flip, 99, 103, false);
        trade(opener + 1, next_id, end_id, side > 0, 3, flip, end, 103, end_price, reissue);
    }

private:
    // On positive prints a sell stop at zero protects the long without
    // triggering; a buy limit at zero likewise rests on the short.
    double old_stop() const { return route == Route::ReplacedZero && side < 0 ? 0 : 100 + side * 10; }
    double old_limit() const { return route == Route::ReplacedZero && side > 0 ? 0 : 100 - side * 10; }
    bool replaces_entry() const {
        return route == Route::Replaced || route == Route::ReplacedTwice || route == Route::ReplacedDistinct
            || route == Route::ReplacedZero || route == Route::ReplacedReissue || route == Route::TwoLots
            || route == Route::EndedStop || route == Route::ReplacedFifo;
    }
    bool reissues() const { return route == Route::Reissue || route == Route::ReplacedReissue; }
    Book book() const {
        Book result;
        const auto& view = pending_intent_view();
        for (int i = 0; i < view.size(); ++i) {
            pf_pending_order_v1_t row{};
            need(view.copy_v1(i, &row) == 0, "unreadable pending order");
            if (std::string(row.id) == "Entry" && row.limit_price == 100 + side * 6
                && row.qty == 5) ++result.parents;
            if (std::string(row.id) != "Guard") continue;
            ++result.guards;
            result.from = row.from_entry;
            if (std::isfinite(row.limit_price)) result.limit = row.limit_price;
            if (std::isfinite(row.stop_price)) result.stop = row.stop_price;
        }
        return result;
    }
    void on_native_applied_event(const no::ExecutionAppliedEvent& e,
                                 const NativeDecisionContext&) override {
        fills.push_back({e.request().label, e.interval_index(), e.resolved_price,
                         e.closed_units, e.opened_units, e.cursor.point.path_phase == NativePathPhase::Open});
        if (replaces_entry() && e.request().label == "Entry" && e.closed_units == 0) {
            replacement_filled = std::holds_alternative<no::Market>(e.request().trigger);
        }
        if (e.request().label == next_id && e.closed_units > 0 && e.opened_units * side > 0) {
            saw_reversal = true;
        }
    }
    const Route route;
    const int side;
    const std::string next_id;
    int seen = 0;
    bool saw_reversal = false;
    bool replacement_filled = false;
    std::array<double, bars> positions{};
    std::array<Book, bars> books{};
    std::vector<Fill> fills;
};

// Two written closes target the same lot after the turn. Only the
// second supplies a comment; the first gets its text at read time.
bool numbered_close_after_reversal(const std::array<Bar, bars>& tape) {
    struct Probe final : source::PineStrategyHost {
        using PineStrategyHost::closed_trade_exit_comment;
        using PineStrategyHost::closed_trade_exit_id;
        std::vector<std::string> keys;
        std::vector<std::string> labels;

        void on_source_bar(const Bar&) override {
            const int i = pine_bar_index();
            if (i == 0) {
                strategy_entry("First", true, na, na, 2);
                strategy_exit("Guard", "First", 120, 80);
            }
            if (i == flip - 1) strategy_entry("Turn", false, na, na, 3);
            if (i == flip) strategy_close("Turn", "", 1, na, false, 1);
            if (i == flip + 1) strategy_close("Turn", "done", 2, na, false, 2);
            for (const auto& order : source::OrderLinkTest::active(link_).machine.orders())
                if (order.close) keys.push_back(order.terms.key);
        }
        void on_native_applied_event(const no::ExecutionAppliedEvent& e,
                                     const NativeDecisionContext&) override {
            labels.push_back(e.request().label);
        }
    } host;
    host.configure_pine_strategy({});
    host.set_syminfo_mintick(0.25);
    host.set_syminfo_metadata("qty_step", 1);
    host.run(tape.data(), bars, "15", "15", false);
    if (host.last_run_status() || !host.last_error().empty() || host.labels.size() != 4
        || host.trade_count() != 3 || host.keys.size() != 2) {
        std::cerr << "NOT COMPARED numbered close: status " << host.last_run_status()
                  << "/0, error '" << host.last_error() << "'/'', fills " << host.labels.size()
                  << "/4, trades " << host.trade_count() << "/3, keys " << host.keys.size() << "/2\n";
        return false;
    }
    Checks c{"numbered close after reversal"};
    c.equal("reversal order", host.labels[1], "Turn");
    c.equal("reversal exit", host.get_trade(0).exit_id, "Turn");
    c.equal("first order", host.keys[0], "Close entry(s) order strategy.close_0");
    c.equal("second order", host.keys[1], "Close entry(s) order strategy.close_1");
    for (int i : {1, 2}) {
        const auto trade = host.get_trade(i);
        c.equal("close request", host.labels[i + 1], host.keys[i - 1]);
        c.equal("entry", trade.entry_id, "Turn");
        // Only the second strategy.close("Turn") supplied a comment.
        c.equal("exit id", trade.exit_id, "Close entry(s) order Turn");
        c.equal("raw exit comment", trade.exit_comment, i == 1 ? "Close entry(s) order Turn" : "done");
        c.equal("displayed exit id", host.closed_trade_exit_id(i), "Close entry(s) order Turn");
        c.equal("displayed exit text", host.closed_trade_exit_comment(i),
                i == 1 ? "Close entry(s) order Turn" : "done");
    }
    return c.ok;
}

// Rule 5 permits only one standing order per id. Keep the waiting
// bracket on a separate id while a different entry is replaced and turns.
class OtherChain final : public waiting_exit::Host {
public:
    explicit OtherChain(int side) : waiting_exit::Host(true), side(side) {}
    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        need(i == callbacks++, "missing chart bar");
        if (i == 0) {
            strategy_entry("Park", side > 0, 100 - side * 35, na, 3);
            strategy_exit("Guard", "Park", 100 + side * 25, 100 - side * 25);
        }
        if (i == 1) {
            strategy_entry("Park", side > 0, 100 - side * 34, na, 3);
            strategy_entry("Entry", side < 0, 100 + side * 30, na, 5);
            need(projected("Park") == 1 && projected("Entry") == 1, "expected two priced entries");
        }
        if (i == 2) {
            strategy_entry("Entry", side < 0, na, na, 5);
        }
        if (i == flip - 1) {
            const auto lots = native_open_lots(100);
            need(lots.size() == 1 && lots[0].entry_label == "Entry" && lots[0].signed_units == -side * 5
                 && projected("Park") == 1,
                 "expected the other chain's lot beside Guard's resting parent");
            pf_pending_order_v1_t guard{};
            need(projected("Guard", &guard) == 1 && std::string(guard.from_entry) == "Park"
                 && guard.limit_price == 100 + side * 25 && guard.stop_price == 100 - side * 25,
                 "expected the two waiting prices for Park");
            strategy_entry("Entry", side > 0, na, na, 3);
        }
    }
    void compare(Checks& c) const {
        need(last_run_status() == 0 && last_error().empty() && callbacks == flip + 2
             && seeded && reversed, "missing identified fills from the two independent chains");
        c.equal("following position", physical_position().signed_units, side * 3);
        c.equal("closed trades", closed_trade_count(), 1U);
        c.equal("waiting parent", projected("Park"), 1);
        c.equal("waiting bracket", projected("Guard"), 1);
    }
private:
    void on_native_applied_event(const no::ExecutionAppliedEvent& e, const NativeDecisionContext&) override {
        if (e.request().label == "Entry" && !e.closed_units) {
            seeded = e.interval_index() == 3
                && e.resolved_price == 100 && e.opened_units == -side * 5 && e.closed_units == 0;
            opening = e.handle().incarnation;
        }
        if (e.opened_units != side * 3 || e.closed_units != 5 || e.closed_trade_count != 1) return;
        const auto lot = get_trade(static_cast<int>(e.first_trade_index));
        reversed = e.interval_index() == flip && e.resolved_price == 103 && e.request().label == "Entry"
            && std::holds_alternative<no::Market>(e.request().trigger)
            && lot.entry_id == "Entry" && lot.entry_incarnation == opening;
    }
    int side, callbacks = 0;
    bool seeded = false, reversed = false;
    std::uint64_t opening = 0;
};
} // namespace

int main() {
    const auto tape = prices();
    int status = numbered_close_after_reversal(tape) ? 0 : 1;
    for (int side : {-1, 1}) {
        Checks c{std::string("ANY other replacement chain") + (side < 0 ? " into short" : " into long")};
        try {
            OtherChain host(side);
            host.run(tape.data(), flip + 2, "15", "15", false);
            if (!host.last_error().empty()) throw std::runtime_error(host.last_error());
            host.compare(c);
            if (c.ok) std::cout << "PASS " << c.name << '\n';
            else status = std::max(status, 1);
        } catch (const std::exception& e) {
            std::cerr << "NOT COMPARED " << c.name << ": " << e.what() << '\n';
            status = 2;
        }
    }
    struct Case { const char* name; Route route; int cap; };
    for (const auto c : {Case{"ANY replaced opener", Route::Replaced, 1},
                         Case{"ANY replaced opener zero level", Route::ReplacedZero, 1},
                         Case{"ANY replaced opener fresh exit", Route::ReplacedReissue, 1},
                         Case{"ANY replaced opener second lot", Route::TwoLots, 2},
                         Case{"ANY replaced opener cancelled bracket", Route::EndedStop, 1},
                         Case{"FIFO replaced opener", Route::ReplacedFifo, 1},
                         Case{"ANY replaced opener pyramid 2", Route::Replaced, 2},
                         Case{"ANY twice replaced opener", Route::ReplacedTwice, 1},
                         Case{"ANY replaced opener distinct entry", Route::ReplacedDistinct, 1},
                         Case{"ANY attached", Route::Attached, 1},
                         Case{"ANY attached pyramid 2", Route::Attached, 2},
                         Case{"ANY held", Route::Held, 1},
                         Case{"ANY distinct entry", Route::Distinct, 1},
                         Case{"FIFO attached", Route::Fifo, 1},
                         Case{"ANY reissued", Route::Reissue, 1}}) {
        for (int side : {-1, 1}) {
            Checks checks{std::string(c.name) + (side < 0 ? " into short" : " into long")};
            try {
                Host host(c.route, side, c.cap);
                host.run(tape.data(), bars, "15", "15", false);
                if (!host.last_error().empty()) throw std::runtime_error(host.last_error());
                host.compare(checks);
                if (checks.ok) std::cout << "PASS " << checks.name << '\n';
                else status = std::max(status, 1);
            } catch (const std::exception& e) {
                std::cerr << "NOT COMPARED " << checks.name << ": " << e.what() << '\n';
                status = 2;
            }
        }
    }
    return status;
}
