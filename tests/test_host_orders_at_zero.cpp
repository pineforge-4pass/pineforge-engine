// SPDX-License-Identifier: Apache-2.0
// A price of exactly 0 is a price like any other for the orders of a C++ program, beside a script as well as alone.
// Two of TradingView's rules read it otherwise: the way of a bar doesn't see the nearest stop or limit at 0, and a
// trail with a start of 0 has none. They hold for the calls of the script ("Native orders beside a script",
// docs/pages/native-engine.md).
//
// Each row is played by a program alone and beside a script that does nothing, and both have the same line. It is
// derived from "0 is a level like any other" and "0 is a start like any other" in the same guide, and the prices are
// made up. The rows with a "*" were red before, beside the script: there these orders went by its rules.
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <type_traits>
#include <variant>
#include <vector>

namespace {
using namespace pineforge;
namespace no = native_order;
using no::Limit;
using no::Stop;
using no::Trail;
constexpr std::int64_t minute = 60000;

struct Order {
    const char* label;
    no::OrderIntent intent;
    no::Trigger trigger;
    int bar = 0;                  // it is sent at the close of this one,
    const char* behind = nullptr; // or when the program hears of the fill of this other order
};

using Prices = std::vector<std::array<double, 4>>; // open, high, low and close of each bar
struct Row {
    const char* name;
    Prices prices;
    std::vector<Order> orders;
    const char* expected;
    bool trades = false; // behind the first bar each price is a single trade
};

const Order buys{"a", no::Transact{1}, no::Market{}}, sells{"a", no::Transact{-1}, no::Market{}};
const no::Reduce one{no::ExplicitUnits{1}};
const no::HostSized the_list{no::HostSizedKind::Close, std::nullopt}; // the lots of all other orders of the row
const Prices falls{{2, 2, 2, 2}, {2, 2, -3, -3}}, rises{{-2, -2, -2, -2}, {-2, 3, -2, 3}};
const Prices jumps{{2, 2, 2, 2}, {2, -3, -3, -3}};

// "1 own 0/-1@0" says that the order `own` closes nothing in bar 1 and opens one unit below zero, at a price of 0.
const Row rows[] = {
    {"* a stop on the way down", falls, {{"own", no::Transact{-1}, Stop{0}}}, "1 own 0/-1@0, holds -1"},
    {"* a stop on the way up", rises, {{"own", no::Transact{1}, Stop{0}}}, "1 own 0/1@0, holds 1"},
    {"* a stop behind another one at 0", falls,
     {{"own", no::Transact{-1}, Stop{0}}, {"far", no::Transact{-1}, Stop{-1}}},
     "1 own 0/-1@0, 1 far 0/-1@-1, holds -2"},
    {"* a limit at 0 ahead of a stop", falls,
     {{"own", no::Transact{1}, Limit{0}}, {"far", no::Transact{-1}, Stop{-1}}},
     "1 own 0/1@0, 1 far 1/0@-1, holds 0"},
    // The limit is good where the stop is met.
    {"* a limit behind a stop at 0", falls, {{"own", no::Transact{-1}, no::StopLimit{0, -1}}},
     "1 own 0/-1@0, holds -1"},
    {"* a trail two behind its best price of 2", {{2, 2, 2, 2}, {2, 2, 2, 2}, {2, 2, -3, -3}},
     {buys, {"own", one, Trail{2, std::nullopt}, 1}}, "1 a 0/1@2, 2 own 1/0@0, holds 0"},
    {"* a trail without a distance where the way turns at 0", {{-2, -2, -2, -2}, {-2, -2, -2, -2}, {-2, 0, -5, -5}},
     {buys, {"own", one, Trail{0, std::nullopt}, 1}}, "1 a 0/1@-2, 2 own 1/0@0, holds 0"},
    // Each waits for its start, and its best price is that of the corner behind it.
    {"* a trail of a short that starts at 0", {{3, 3, 3, 3}, {3, 3, 3, 3}, {3, 3, -2, 0}},
     {sells, {"own", one, Trail{1, 0.0}, 1}}, "1 a 0/-1@3, 2 own 1/0@-1, holds 0"},
    {"* a trail of a long that starts at 0", {{-3, -3, -3, -3}, {-3, -3, -3, -3}, {-3, 2, -3, 0}},
     {buys, {"own", one, Trail{1, 0.0}, 1}}, "1 a 0/1@-3, 2 own 1/0@1, holds 0"},
    // The same for the lots of a list, sent before the first of them is there.
    {"* a trail of a list, three behind its best price of 3", {{3, 3, 3, 3}, {3, 3, 3, 3}, {3, 3, -3, -2}},
     {buys, {"own", the_list, Trail{3, std::nullopt}}}, "1 a 0/1@3, 2 own 1/0@0, holds 0"},
    {"* a trail of a list whose best price is 0", {{-3, -3, -3, -3}, {-3, -3, -3, -3}, {-3, 0, -3, -2}},
     {buys, {"own", the_list, Trail{1, std::nullopt}}}, "1 a 0/1@-3, 2 own 1/0@-1, holds 0"},
    {"* a trail of a list that starts at 0", {{-3, -3, -3, -3}, {-3, -3, -3, -3}, {-3, 2, -3, 0}},
     {buys, {"own", the_list, Trail{1, 0.0}}}, "1 a 0/1@-3, 2 own 1/0@1, holds 0"},

    // From one single trade to the next. The order that was sent first goes first.
    {"* a stop at 0 ahead of a limit", jumps,
     {buys, {"own", no::Transact{-2}, Stop{0}, 0, "a"}, {"now", no::Transact{1}, Limit{5}, 0, "a"}},
     "1 a 0/1@2, 1 own 1/-1@-3, 1 now 1/0@-3, holds 0", true},
    // "A later print that jumps over the limit fills it at the limit's own price" (the same guide).
    {"a limit at 0", jumps, {{"own", no::Transact{1}, Limit{0}}}, "1 own 0/1@0, holds 1", true},
    {"a limit between two ticks behind 0", jumps, {{"own", no::Transact{1}, Limit{-0.5}}},
     "1 own 0/1@-0.5, holds 1", true},
    {"a limit at 0 between two trades on its tick", {{2, 2, 2, 2}, {0.25, -0.25, -0.25, -0.25}},
     {{"own", no::Transact{1}, Limit{0}}}, "1 own 0/1@0, holds 1", true},
};

template<class Engine>
struct Player : Engine {
    const Row& row;
    std::ostringstream log;
    std::optional<no::CohortHandle> list;

    explicit Player(const Row& played) : row(played) {}

    static bool closes_list(const Order& order) { return std::holds_alternative<no::HostSized>(order.intent); }
    void send(const Order& order) {
        no::Request request;
        request.intent = order.intent;
        request.trigger = order.trigger;
        request.label = order.label;
        if (!list && std::any_of(row.orders.begin(), row.orders.end(), closes_list)) list = this->cohort_open();
        if (closes_list(order)) request.owner = no::BindCohort{*list};
        const auto answer = this->submit(request);
        if (!answer.handle) log << order.label << " rejected, ";
        else if (list && !closes_list(order)) this->cohort_add(*list, *answer.handle);
    }
    no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        auto terms = Engine::resolve_execution_terms(facts);
        if (std::holds_alternative<no::BindCohort>(facts.definition->request.owner))
            terms.units = facts.scope_exposure_units;
        return terms;
    }
    void calculates(int bar) {
        for (const auto& order : row.orders)
            if (!order.behind && order.bar == bar) send(order);
    }
    void hears(const no::ExecutionAppliedEvent& fill) {
        const std::string label = fill.request().label;
        log << fill.interval_index() << ' ' << label << ' ' << fill.closed_units << '/' << fill.opened_units + 0.0
            << '@' << fill.resolved_price + 0.0 << ", ";
        for (const auto& order : row.orders)
            if (order.behind && label == order.behind) send(order);
    }
    std::string walk() {
        std::vector<Bar> bars;
        for (const auto& p : row.prices)
            bars.push_back({p[0], p[1], p[2], p[3], 1, minute * static_cast<std::int64_t>(bars.size() + 1)});
        const int count = static_cast<int>(bars.size());
        if (row.trades) {
            bool fed = this->stream_begin(bars.data(), 1, "1", "1");
            std::uint64_t number = 0;
            for (const double price : row.prices[1]) {
                ++number;
                fed = fed && this->stream_push_tick({2 * minute + static_cast<std::int64_t>(number), number, price, 1});
            }
            if (!fed || !this->stream_end()) log << "not fed, ";
        } else if constexpr (std::is_same_v<Engine, NativeStrategyHost>) {
            this->run(bars.data(), count);
        } else {
            this->run(bars.data(), count, "1", "1");
        }
        log << "holds " << this->physical_position().signed_units + 0.0;
        if (!this->last_error().empty()) log << ", error: " << this->last_error();
        return log.str();
    }
};

struct Alone final : Player<NativeStrategyHost> {
    using Player::Player;

    void on_native_bar(const Bar&, const NativeDecisionContext& context) override {
        calculates(static_cast<int>(context.coordinate.interval_index));
    }
    void on_native_applied(const no::ExecutionAppliedEvent& fill, const NativeDecisionContext&) override {
        hears(fill);
    }
    std::string play() {
        NativeRunSpec spec;
        spec.identity = {"at-zero", 1};
        spec.input_tf = spec.script_tf = "1";
        spec.tickerid = "TEST:ZERO";
        spec.timezone = "UTC";
        spec.session = "24x7";
        spec.initial_capital = 1000000;
        spec.price_tick = spec.point_value = spec.account_fx = 1;
        spec.legacy_tolerance = NativeFeedTolerance::BatchStructuralBars; // takes a price of 0 and those below
        if (configure_native(spec).status != NativeSetupStatus::Applied) return "not configured";
        return walk();
    }
};

struct Beside final : Player<source::PineStrategyHost> {
    using Player::Player;

    void on_source_bar(const Bar&) override { calculates(pine_bar_index()); }
    void on_native_applied_event(const no::ExecutionAppliedEvent& fill, const NativeDecisionContext&) override {
        hears(fill);
    }
    std::string play() {
        source::PineStrategyConfig config;
        config.initial_capital = 1000000;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
        return walk();
    }
};
}  // namespace

int main() {
    int failures = 0;
    for (const auto& row : rows) {
        const auto check = [&](const char* who, const std::string& got) {
            if (got == row.expected) return;
            ++failures;
            std::cerr << "FAIL " << row.name << ", " << who << "\n  got:  " << got << "\n  want: " << row.expected
                      << '\n';
        };
        check("a program alone", Alone(row).play());
        check("beside a script", Beside(row).play());
    }
    return failures ? 1 : 0;
}
