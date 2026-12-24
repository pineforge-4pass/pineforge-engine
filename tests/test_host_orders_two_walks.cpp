// SPDX-License-Identifier: Apache-2.0
// One rule stands in two places, and this test holds them equal: change them together.
//   NativeOrderLink::Visit::has_turn() and halts_at(), src/native_order_link.cpp: a program
//   OrderLink::Run::Requests::takes(), halts_at() and meet_lots(), src/source/order_link_requests.cpp:
//   a host that sends its orders beside a script
// The rule: an order at a price that is sent on a stretch of the way has not seen the price there,
// and neither has a child that says so of the fill that arms it. On the rest of that stretch it has
// its turn only where the way comes to its level, and the limit behind a stop only where the way comes
// to that one, too. From the next point of the bar on it is an order like any other. A trail without a
// start begins with the price there.
//
// Derived from that rule, not measured. Bar 1 goes from 110 to 116, down to 100 and up to 108. The
// entry `a` trades on the way up at 112 or on the way down at 106, and then `own` sells one of its
// three units. Each row is played four times, sent in the notice of the entry's fill and as a child
// of the entry, by a program and beside a script, and all four have the same line.
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <limits>
#include <sstream>
#include <string>
#include <variant>

namespace {
using namespace pineforge;
namespace no = native_order;
constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr double up = 112, down = 106;

struct Row {
    const char* name;
    double entry; // up or down
    no::Trigger trigger;
    double price; // at which `own` trades
};

const Row rows[] = {
    {"up, a limit ahead", up, no::Limit{114}, 114},
    {"up, a stop ahead, which is reached", up, no::Stop{114}, 114},
    {"up, a limit behind, which is reached", up, no::Limit{111}, 116},
    {"up, a stop behind", up, no::Stop{111}, 111},
    {"up, a limit at the place itself", up, no::Limit{112}, 116},
    {"up, a stop at the place itself", up, no::Stop{112}, 112},
    {"down, a stop ahead", down, no::Stop{104}, 104},
    {"down, a limit ahead, which is reached", down, no::Limit{104}, 104},
    {"down, a stop behind, which is reached", down, no::Stop{107}, 100},
    {"down, a limit behind", down, no::Limit{107}, 107},
    {"down, a stop at the place itself", down, no::Stop{106}, 100},
    {"down, a limit at the place itself", down, no::Limit{106}, 106},
    // The stops are met at 104, and at 111 on the next stretch.
    {"down, a stop-limit whose limit lies ahead", down, no::StopLimit{104, 102}, 102},
    {"down, a stop-limit whose limit lies behind the corner", down, no::StopLimit{104, 98}, 100},
    {"up, a stop-limit behind", up, no::StopLimit{111, 109}, 111},
    {"down, a trail", down, no::Trail{1, std::nullopt}, 105},
    {"down, a trail without a distance", down, no::Trail{0, std::nullopt}, 106},
};

template<class Engine>
struct Player : Engine {
    const Row& row;
    const bool child; // or sent when the host hears of the fill
    std::ostringstream log;

    Player(const Row& played, bool as_child) : row(played), child(as_child) {}

    void send_own() {
        no::Request own;
        own.intent = no::Reduce{no::ExplicitUnits{1}};
        own.trigger = row.trigger;
        own.label = "own";
        if (child)
            for (const auto& waiting : this->native_working_requests()) {
                no::WaitForApplied owner{waiting.definition->handle};
                owner.first_match = no::NativeArmFirstMatch::AfterArmPrint;
                own.owner = owner;
            }
        if (!this->submit(own).handle) log << "own rejected, ";
    }
    void hears(const no::ExecutionAppliedEvent& fill) {
        const std::string label = fill.request().label;
        log << fill.interval_index() << ' ' << label << ' ' << fill.closed_units << '/' << fill.opened_units + 0.0
            << '@' << fill.resolved_price << ", ";
        if (label == "a" && !child) send_own();
    }
    std::string line(double units) {
        log << "holds " << units;
        if (!this->last_error().empty()) log << ", error: " << this->last_error();
        return log.str();
    }
};

const Bar bars[] = {{100, 100, 100, 100, 1, 60000}, {110, 116, 100, 108, 1, 120000}, {108, 108, 108, 108, 1, 180000}};

struct Program final : Player<NativeStrategyHost> {
    using Player::Player;
    int calculations = 0;

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        if (calculations++) return;
        no::Request entry;
        entry.intent = no::Transact{3};
        if (row.entry == up) entry.trigger = no::Stop{up};
        else entry.trigger = no::Limit{down};
        entry.label = "a";
        submit(entry);
        if (child) send_own();
    }
    void on_native_applied(const no::ExecutionAppliedEvent& fill, const NativeDecisionContext&) override {
        hears(fill);
    }
    std::string play() {
        NativeRunSpec spec;
        spec.identity = {"two-walks", 1};
        spec.input_tf = spec.script_tf = "1";
        spec.tickerid = "TEST:WALKS";
        spec.timezone = "UTC";
        spec.session = "24x7";
        spec.initial_capital = 1000000;
        spec.price_tick = spec.point_value = spec.account_fx = 1;
        if (configure_native(spec).status != NativeSetupStatus::Applied) return "not configured";
        run(bars, 3);
        return line(physical_position().signed_units);
    }
};

struct Beside final : Player<source::PineStrategyHost> {
    using Player::Player;

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        strategy_entry("a", true, row.entry == down ? down : none, row.entry == up ? up : none, 3);
        if (child) send_own();
    }
    void on_native_applied_event(const no::ExecutionAppliedEvent& fill, const NativeDecisionContext&) override {
        hears(fill);
    }
    std::string play() {
        source::PineStrategyConfig config;
        config.initial_capital = 1000000;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
        run(bars, 3, "1", "1");
        return line(signed_position_size());
    }
};
}  // namespace

int main() {
    int failures = 0;
    for (const auto& row : rows)
        for (const bool child : {false, true}) {
            std::ostringstream expected;
            expected << "1 a 0/3@" << row.entry << ", 1 own 1/0@" << row.price << ", holds 2";
            const auto check = [&](const char* who, const std::string& got) {
                if (got == expected.str()) return;
                ++failures;
                std::cerr << "FAIL " << row.name << (child ? ", a child, " : ", in the notice, ") << who
                          << "\n  got:  " << got << "\n  want: " << expected.str() << '\n';
            };
            check("a program", Program(row, child).play());
            check("beside a script", Beside(row, child).play());
        }
    return failures ? 1 : 0;
}
