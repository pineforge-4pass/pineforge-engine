// SPDX-License-Identifier: Apache-2.0
// Where the close behind a reached fill cap trades: a script's at the next halt,
// a native program's at once, at the fill's own price.
#include "native_current_fixture.hpp"

#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <limits>
#include <variant>

namespace {
using namespace r4_test;

constexpr Bar opening_bars[] = {
    {90, 90, 90, 90, 1, T},
    {100, 108, 97, 103, 1, T + 60'000},
};
constexpr Bar crossing_bars[] = {
    opening_bars[0], opening_bars[1],
    {110, 110, 110, 110, 1, T + 120'000},
};

struct Book : source::PineStrategyHost {
    Book() {
        source::PineStrategyConfig config;
        config.initial_capital = 100'000;
        config.margin_long = config.margin_short = 0;
        config.process_orders_on_close = false;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_timezone("UTC");
        set_pine_risk_max_intraday_filled_orders(2);
    }

    std::uint64_t fills() const { return broker_fill_event_seq_; }
};

struct OpeningBook final : Book {
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        constexpr double none = std::numeric_limits<double>::quiet_NaN();
        strategy_order("first", true, 2);
        strategy_order("second", true, 3);
        strategy_exit("cut", "first", 100, none, none, none, none, none, "", 1);
    }
};

struct CrossingBook final : Book {
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        strategy_order("buy", true, 4);
        strategy_order("trim", false, 1, 105);
    }
};

NativeRunSpec risk_spec() {
    auto s = spec("native-risk-round-place");
    s.initial_capital = 100'000;
    s.price_tick = 1;
    s.close_execution = NativeCloseExecution::NextEligiblePoint;
    NativeRiskLimits limits;
    limits.max_fills_per_day = 2;
    limits.action = NativeRiskAction::FlattenAndBlock;
    s.risk = limits;
    return s;
}

struct RiskHost final : Host {
    void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
        Host::on_native_bar(bar, context);
        if (context.coordinate.interval_index != 0) return;
        const auto first = put(*this, tx(2, "first"));
        put(*this, tx(3, "second"));
        auto cut = reduce(1, "cut");
        cut.trigger = no::Limit{100};
        cut.owner = no::WaitForApplied{first};
        put(*this, cut);
    }
};

struct Expected {
    const char* entry;
    const char* exit;
    double units;
    int first, last;
    double buy, sell;
    bool is_long = true;
};

constexpr auto reason = "Close Position (Max number of filled orders in one day)";
constexpr auto kernel = "__kernel_risk__";

// Both buys trade before the next pass takes the limit. A script's account then
// closes 2 + 3 - 1 = 4 units in one fill, oldest lot first.
constexpr Expected opening_trades[] = {
    {"first", "cut", 1, 1, 1, 100, 100},
    {"first", reason, 1, 1, 1, 100, 100},
    {"second", reason, 3, 1, 1, 100, 100},
};
// expectation corrected: native 1, 1 and 3 units -> 2 and 3, because the second buy reaches the number and
// all five units go behind it, before "cut" has its turn. Source: docs/pages/native-engine.md, "Counting fills".
constexpr Expected native_opening_trades[] = {
    {"first", kernel, 2, 1, 1, 100, 100},
    {"second", kernel, 3, 1, 1, 100, 100},
};

// From 100 the low at 97 comes first. The sale at 105 counts as fill two. A
// script's account sees the three remaining units at the high of 108.
constexpr Expected crossing_trades[] = {
    {"buy", "trim", 1, 1, 1, 100, 105},
    {"buy", reason, 3, 1, 1, 100, 108},
};
// expectation corrected: native 108 -> 105, because a native limit is tested behind each fill and closes
// at that fill's price. Source: docs/pages/native-engine.md, "Risk limits".
constexpr Expected native_crossing_trades[] = {
    {"buy", "trim", 1, 1, 1, 100, 105},
    {"buy", kernel, 3, 1, 1, 100, 105},
};

void compare(const char* host, int index, const Trade& got, const Expected& want) {
    if (got.is_long == want.is_long && got.entry_id == want.entry && got.exit_id == want.exit
        && got.qty == want.units && got.entry_bar_index == want.first && got.exit_bar_index == want.last
        && got.entry_price == want.buy && got.exit_price == want.sell) return;
    ++failures;
    std::cerr << "FAIL " << host << " trade " << index + 1 << ": expected "
              << (want.is_long ? "long " : "short ") << want.units
              << ' ' << want.entry << " on " << want.first << '@' << want.buy << " -> "
              << want.exit << " on " << want.last << '@' << want.sell << ", got "
              << (got.is_long ? "long " : "short ") << got.qty << ' ' << got.entry_id
              << " on " << got.entry_bar_index << '@' << got.entry_price << " -> "
              << got.exit_id << " on " << got.exit_bar_index << '@' << got.exit_price << '\n';
}

template<std::size_t N>
void compare_trades(const char* name, const BacktestEngine& host, const Expected (&trades)[N]) {
    if (host.closed_trade_count() != N) {
        ++failures;
        std::cerr << "FAIL trades: " << name << ' ' << host.closed_trade_count() << ", expected " << N
                  << "; individual trades NOT COMPARED\n";
        return;
    }
    for (int i = 0; i < host.trade_count(); ++i) compare(name, i, host.get_trade(i), trades[i]);
}

void check_round(const RiskHost& host) {
    const auto accepted = events<no::AcceptedEvent>(host);
    const auto armed = events<no::ArmedEvent>(host);
    const auto fired = events<no::NativeRiskEvent>(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    // expectation corrected: 4 -> 3 fills, because "cut" finds nothing left behind the close.
    if (accepted.size() != 4 || armed.size() != 1 || fired.size() != 1 || fills.size() != 3) {
        ++failures;
        std::cerr << "FAIL accepted " << accepted.size() << "/4, arms " << armed.size()
                  << "/1, breaches " << fired.size() << "/1, fills " << fills.size()
                  << "/3; fill order NOT COMPARED\n";
        return;
    }
    CHECK(fills[0].request().label == "first" && fills[0].opened_units == 2);
    CHECK(fills[1].request().label == "second" && fills[1].opened_units == 3);
    CHECK(accepted[2].request().label == "cut" && armed[0].definition->handle == accepted[2].handle());
    CHECK(fills[0].ordinal < armed[0].ordinal && armed[0].ordinal < fills[1].ordinal);
    CHECK(fired[0].kind == no::RiskLimitKind::MaxFillsPerDay && fired[0].limit == 2);
    CHECK(fired[0].cursor.point.interval_index == 1);
    CHECK(fired[0].cursor.point.path_phase == NativePathPhase::Open);
    CHECK(fired[0].cursor.point.ordinal == fills[1].cursor.point.ordinal);

    const auto& order = accepted[3];
    const auto& close = fills[2];
    CHECK(std::count_if(accepted.begin(), accepted.end(), [](const auto& row) {
        return row.definition->origin == no::RequestOrigin::KernelRisk;
    }) == 1);
    CHECK(fills[1].ordinal < order.ordinal && order.ordinal < close.ordinal);
    CHECK(order.definition->origin == no::RequestOrigin::KernelRisk);
    CHECK(std::holds_alternative<no::Flatten>(order.request().intent));
    CHECK(std::holds_alternative<no::Market>(order.request().trigger));
    CHECK(close.handle() == order.handle());
    // expectation corrected: 4 units from trade 1 on -> 5 units from trade 0 on, for the same reason.
    CHECK(close.definition->origin == no::RequestOrigin::KernelRisk && close.first_trade_index == 0);
    CHECK(close.closed_units == 5 && close.closed_trade_count == 2);
    for (const auto& fill : fills) {
        CHECK(fill.interval_index() == 1 && fill.resolved_price == 100);
        CHECK(fill.cursor.point.path_phase == NativePathPhase::Open);
    }
    // expectation corrected: ModeledOHLCOpen -> CurrentExecution, because the close trades at once,
    // the way of a program's own execute_current. The price stays the opening print.
    if (close.cursor.point.provenance != NativePriceProvenance::CurrentExecution) {
        ++failures;
        std::cerr << "FAIL risk close price source " << static_cast<int>(close.cursor.point.provenance)
                  << '/' << static_cast<int>(NativePriceProvenance::CurrentExecution)
                  << " at bar " << close.interval_index() << '@' << close.resolved_price << '\n';
    }
}

template<std::size_t N>
void drive(Book& book, Host& host, const Bar (&bars)[N]) {
    constexpr int count = N;
    const auto setup = host.configure_native(risk_spec()).status;
    if (setup != NativeSetupStatus::Applied) {
        ++failures;
        std::cerr << "FAIL native setup " << static_cast<int>(setup) << '/'
                  << static_cast<int>(NativeSetupStatus::Applied) << ": " << host.last_error()
                  << "; fills and trades NOT COMPARED\n";
        throw r4_test::Stop{};
    }
    book.run(bars, count, "1", "1");
    host.run(bars, count);
    const auto state = host.native_state().kind;
    if (book.last_run_status() || !book.last_error().empty() || book.script_bars_processed() != count
        || state != NativeLifecycleKind::Completed || !host.last_error().empty() || host.calculations != count) {
        ++failures;
        std::cerr << "FAIL Pine status " << book.last_run_status() << "/0, error '" << book.last_error()
                  << "'/'', bars " << book.script_bars_processed() << '/' << count << ", native state "
                  << static_cast<int>(state) << '/' << static_cast<int>(NativeLifecycleKind::Completed)
                  << ", error '" << host.last_error() << "'/'', bars " << host.calculations << '/'
                  << count << "; fills and trades NOT COMPARED\n";
        throw r4_test::Stop{};
    }
    CHECK(book.live_position_size() == 0);
    CHECK(host.physical_position().signed_units == 0);
}

void drive_opening() {
    OpeningBook book;
    RiskHost host;
    drive(book, host, opening_bars);
    CHECK(book.fills() == 4);
    check_round(host);
    compare_trades("Pine", book, opening_trades);
    compare_trades("native", host, native_opening_trades);
}

void drive_crossing() {
    CrossingBook book;
    Host host;
    host.calculation = [](Host& self) {
        if (self.calculations != 1) return;
        put(self, tx(4, "buy"));
        auto trim = tx(-1, "trim");
        trim.trigger = no::Limit{105};
        put(self, trim);
    };
    drive(book, host, crossing_bars);
    CHECK(book.fills() == 3);
    compare_trades("Pine", book, crossing_trades);
    compare_trades("native", host, native_crossing_trades);

    const auto fired = events<no::NativeRiskEvent>(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    if (fired.size() != 1 || fills.size() != 3) {
        ++failures;
        std::cerr << "FAIL breaches " << fired.size() << "/1, fills " << fills.size()
                  << "/3; risk close NOT COMPARED\n";
        return;
    }
    CHECK(fired[0].kind == no::RiskLimitKind::MaxFillsPerDay && fired[0].limit == 2);
    CHECK(fills[1].request().label == "trim" && fills[1].cursor.point.path_phase == NativePathPhase::High);
    const auto& close = fills[2];
    CHECK(close.definition->origin == no::RequestOrigin::KernelRisk && close.first_trade_index == 1);
    CHECK(close.closed_units == 3 && close.closed_trade_count == 1);
}

// The orders of the recorded script. Every fill costs 10, so the two entries
// leave a loss of 20. The closing calculation sends a market close of the 2
// units, then an immediate close of the 1. That cut brings the loss past the
// drawdown limit of 25 with 2 units held, while the older close still waits.
enum class Older { None, Shuts, Turns };

struct DrawdownBook final : source::PineStrategyHost {
    bool buy;
    Older older;

    DrawdownBook(bool is_long, Older what) : buy(is_long), older(what) {
        source::PineStrategyConfig config;
        config.initial_capital = 100'000;
        config.margin_long = config.margin_short = 0;
        config.process_orders_on_close = false;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = 10;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_timezone("UTC");
        set_pine_risk_max_drawdown(25, false);
    }

    void on_source_bar(const Bar&) override {
        constexpr double none = std::numeric_limits<double>::quiet_NaN();
        if (pine_bar_index() == 0) {
            strategy_order("first", buy, 1);
            strategy_order("lot", buy, 2);
        }
        if (pine_bar_index() != 1) return;
        // The last argument is the call's place in the script, as generated code
        // passes it. Two closes with one place are one order, the later call's.
        if (older == Older::Shuts) strategy_close("lot", "", none, none, false, 1);
        strategy_close("first", "", none, none, true, 2);
        // Sent after the immediate close, which counts only the units that the
        // waiting orders leave. It is still older than the account's order.
        if (older == Older::Turns) strategy_order("older", !buy, 3);
    }
};

// Older::Shuts, recorded on TradingView on daily bars (the next open starts a
// day) and on hourly bars (limit and next open in one session): the older close
// shuts the 2 at the open, and the account's order still sells its full 2 and
// opens one lot on the other side. Older::None, their controls: the account's
// order shuts the 2 and nothing is left.
// Older::Turns: the older order of 3 shuts the 2 and opens 1, then the account's
// order opens 2 more. Two lots: docs/order-machine.md, "What a fill opens": what
// is left of a fill opens a lot with the id of the order that fills. Recorded on
// TradingView in this shape for the limit of consecutive losing days.
void drawdown_at_next_open(bool new_day, bool buy, Older older) {
    const Bar bars[] = {
        {100, 100, 100, 100, 1, T},
        {100, 100, 100, 100, 1, T + 60'000},
        {100, 100, 100, 100, 1, T + (new_day ? 86'400'000 : 120'000)},
    };
    DrawdownBook book(buy, older);
    book.run(bars, static_cast<int>(std::size(bars)), "1", "1");
    CHECK(book.last_run_status() == 0 && book.last_error().empty());
    const auto got = book.physical_position();
    const std::size_t lots = older == Older::None ? 0 : older == Older::Shuts ? 1 : 2;
    const double units = (buy ? -1.0 : 1.0) * (older == Older::None ? 0 : older == Older::Shuts ? 2 : 3);
    // Which order shut the 2: the account's own, or the older one before it.
    const auto cause = older == Older::None ? execution::CloseCause::RiskLimit : execution::CloseCause::Script;
    const bool in_turn = book.closed_trade_count() == 2 && book.get_trade(1).entry_id == "lot"
        && book.closed_trade_close_cause(1) == static_cast<int>(cause);
    if (got.signed_units == units && got.lot_count == lots && in_turn) return;
    ++failures;
    std::cerr << "FAIL drawdown " << (buy ? "long" : "short")
              << (new_day ? ", next open in a new day" : ", next open in the same day")
              << ", older order " << static_cast<int>(older) << ": expected " << units << " in " << lots
              << " lots, got " << got.signed_units << " in " << got.lot_count
              << "; the 2 units closed by cause " << static_cast<int>(cause) << " expected\n";
    for (int i = 0; i < book.report_trade_count(); ++i) {
        const auto row = book.get_report_trade(i);
        std::cerr << "  row " << i << ": entry '" << row.entry_id << "' " << (row.is_long ? "long " : "short ")
                  << row.qty << " bar " << row.entry_bar_index << ", exit '" << row.exit_id << "' bar "
                  << row.exit_bar_index << ", cause " << book.closed_trade_close_cause(i)
                  << (row.open_at_end ? ", open at the end\n" : "\n");
    }
}
} // namespace

int main() {
    for (const bool new_day : {false, true})
        for (const bool buy : {true, false}) {
            r4_test::test("drawdown close with no older order",
                          [=] { drawdown_at_next_open(new_day, buy, Older::None); });
            r4_test::test("drawdown close after an older close of the lot",
                          [=] { drawdown_at_next_open(new_day, buy, Older::Shuts); });
            r4_test::test("drawdown close after an older order that turns the position",
                          [=] { drawdown_at_next_open(new_day, buy, Older::Turns); });
        }
    r4_test::test("risk close at the opening halt", drive_opening);
    r4_test::test("risk close after a limit fills on the way to the high", drive_crossing);
    return r4_test::failures ? 1 : 0;
}
