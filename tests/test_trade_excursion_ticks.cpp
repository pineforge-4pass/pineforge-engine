// A lot sees the path and the fills while it is open. Each closed row
// has one unit, point value one and no fee.
#include "entry_amount_fixture.hpp"

#include <pineforge/native_host.hpp>

#include <cmath>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <vector>

namespace {
using namespace entry_amount;
using pineforge::NativePriceGrid;
using pineforge::NativeStrategyHost;

struct Move {
    double up, down;
};

struct Want {
    double entry, exit;
    Move move;
};

bool equal(double a, double b) {
    return std::memcmp(&a, &b, sizeof a) == 0;
}

bool check(const char* name, int side, const NativeStrategyHost& host, bool done,
           const std::vector<Want>& rows) {
    const int count = host.trade_count();
    const bool completed = host.native_state().kind == NativeLifecycleKind::Completed;
    if (!done || !completed || host.last_run_status() != 0 || !host.last_error().empty()
        || count != static_cast<int>(rows.size())) {
        std::cerr << "FAIL " << name << " side=" << side << " NOT COMPARED: ready " << done
                  << "/1 completed " << completed << "/1 status " << host.last_run_status()
                  << "/0 error '" << host.last_error() << "'/'' trades " << count << '/'
                  << rows.size() << '\n';
        return false;
    }
    bool ok = true;
    for (int i = 0; i < count; ++i) {
        const auto got = host.get_trade(i);
        const auto& want = rows[static_cast<std::size_t>(i)];
        if (got.is_long == (side > 0) && equal(got.entry_price, want.entry)
            && equal(got.exit_price, want.exit) && equal(got.qty, 1)
            && equal(got.max_runup, want.move.up) && equal(got.max_drawdown, want.move.down))
            continue;
        std::cerr << "FAIL " << name << " trade " << i << " (side units entry exit runup drawdown)"
                  << " got " << (got.is_long ? 1 : -1) << ' ' << got.qty << ' ' << got.entry_price
                  << ' ' << got.exit_price << ' ' << got.max_runup << ' ' << got.max_drawdown
                  << " expected " << side << " 1 " << want.entry << ' ' << want.exit << ' '
                  << want.move.up << ' ' << want.move.down << '\n';
        ok = false;
    }
    return ok;
}

enum class Order { Hold, Stop, Limit, Add, EnterStop, EnterLimit, Bracket, Bands, Margin };

struct Plan {
    Order order = Order::Hold;
    double level = missing;
    int slip = 0;
    bool partial = false;
    double tick = 0.25;
};

class Book final : public Host {
public:
    Book(int side, Plan plan) : Host(Amount::Fixed), buy_(side > 0), plan_(plan) {
        auto config = fixture_configuration();
        config.slippage = plan.slip;
        if (plan.order == Order::Margin) {
            config.initial_capital = 502;
            config.margin_long = config.margin_short = 50;
            set_syminfo_metadata("qty_step", 1);
        }
        configure_pine_strategy(config);
        set_syminfo_pointvalue(1);
        set_syminfo_mintick(plan.tick);
        if (plan.order == Order::Bands) {
            const double boundary = 11;
            const double ticks[] = {0.25, 0.5};
            set_price_tick_table(&boundary, ticks, 1);
        }
        // Force the profit leg first. The entry and limit exit both fill
        // before the path can revisit the opening price.
        if (plan.order == Order::Bracket) set_path_order(buy_ ? 1 : 2);
    }

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        const auto order = plan_.order;
        const double level = plan_.level;
        if (last_bar == 0) {
            strategy_entry("E", buy_, order == Order::EnterLimit ? level : missing,
                           order == Order::EnterStop ? level : missing,
                           plan_.partial || order == Order::Margin ? 2 : 1);
            if (order == Order::Bracket) strategy_exit("X", "E", level, missing);
        }
        if (last_bar == 1) {
            if (order == Order::Add) strategy_entry("A", buy_, missing, level, 1);
            if (order == Order::Stop || order == Order::Limit)
                strategy_exit("X", "E", order == Order::Limit ? level : missing,
                              order == Order::Stop ? level : missing,
                              missing, missing, missing, plan_.partial ? 50 : 100);
        }
        if (last_bar == 2 && live_position_size() != 0) strategy_close_all();
    }

    // The closed row also folds in its fill. Read the surviving unit right
    // at the trigger, before another print can hide a wrong trigger mark.
    void on_native_applied_event(const no::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        if (event.request().label != (plan_.partial ? "X" : "A")) return;
        const auto lots = native_open_lots(missing);
        if (!lots.empty()) at_trigger = {lots.front().favorable_excursion,
                                         lots.front().adverse_excursion};
    }

    Move at_trigger{missing, missing};

private:
    bool buy_;
    Plan plan_;
};

class Bare final : public NativeStrategyHost {
public:
    Bare(int side, bool gap, int slip) : side_(side), gap_(gap), slip_(slip) {}

    void on_native_bar(const Bar&, const NativeDecisionContext& context) override {
        const int i = context.coordinate.interval_index;
        if (i == 0) (void)submit({no::Transact{side_ * (slip_ ? 2 : 1)}, "E", ""});
        if (i == 1 && gap_) (void)submit({no::Transact{-side_}, "X", "", no::Stop{10 - side_}});
        if (i == 1 && slip_) (void)submit({no::Reduce{no::ExplicitUnits{1}}, "R", ""});
        if (i == 2 && !gap_) (void)submit({no::Flatten{}, "X", ""});
    }

    bool drive(const std::vector<Bar>& bars, NativePriceGrid grid) {
        pineforge::NativeRunSpec spec;
        spec.identity = {"trade-marks", 1};
        spec.input_tf = spec.script_tf = "1";
        spec.tickerid = "TEST:MARKS";
        spec.timezone = "UTC";
        spec.session = "24x7";
        spec.initial_capital = 20000;
        spec.point_value = spec.account_fx = 1;
        spec.price_tick = 0.25;
        spec.slippage_ticks = slip_;
        spec.price_grid = grid;
        spec.grid_rounding = pineforge::NativeGridRounding::HalfUp;
        if (configure_native(spec).status != pineforge::NativeSetupStatus::Applied) return false;
        run(bars.data(), static_cast<int>(bars.size()));
        return true;
    }

private:
    double side_;
    bool gap_;
    int slip_;
};

using Tape = std::vector<Bar>;

bool pine(const char* name, int side, Plan plan, const Tape& bars,
          const std::vector<Want>& rows) {
    Book book(side, plan);
    const bool done = book.completed(bars);
    bool ok = check(name, side, book, done, rows);
    if (!done || book.trade_count() != static_cast<int>(rows.size())) return false;
    if (plan.order == Order::Margin && book.get_trade(0).exit_comment != "Margin call") {
        std::cerr << "FAIL " << name << " side=" << side << " NOT COMPARED: first exit '"
                  << book.get_trade(0).exit_comment << "'/'Margin call'\n";
        ok = false;
    }
    if (plan.partial || plan.order == Order::Add) {
        const auto want = rows.front().move;
        const auto got = book.at_trigger;
        if (!equal(got.up, want.up) || !equal(got.down, want.down)) {
            std::cerr << "FAIL " << name << " side=" << side << " at fill runup " << got.up
                      << '/' << want.up << " drawdown " << got.down << '/' << want.down << '\n';
            ok = false;
        }
    }
    return ok;
}

bool native(const char* name, int side, NativePriceGrid grid, const Tape& bars,
            const std::vector<Want>& rows, bool gap = false, int slip = 0) {
    Bare book(side, gap, slip);
    const bool done = book.drive(bars, grid);
    return check(name, side, book, done, rows);
}

// Express a bar's high and low as its best and worst prices for this side.
Bar path(int i, int side, double open, double best, double worst, double close) {
    return side > 0 ? bar(i, open, best, worst, close) : bar(i, open, worst, best, close);
}

int prints(int side) {
    int failed = 0;
    const auto from_prices = [side](double high, double low) {
        // All moves here are in [0.1, 10). The other cases are exact quarters.
        const auto money = [](double move) {
            const double scale = move < 1 ? 1e10 : 1e9;
            return std::round(move * scale) / scale;
        };
        // expectation corrected: 0.16000000000000014 -> 0.16, because rule 17 rounds the gain or loss once to ten significant digits.
        const double above = money(high - 10);
        // expectation corrected: 0.11999999999999922 -> 0.12, because rule 17 rounds the gain or loss once to ten significant digits.
        const double below = money(10 - low);
        return side > 0 ? Move{above, below} : Move{below, above};
    };
    const auto held = [&](const char* name, double high, double low, double top,
                          double bottom, Plan plan = {}) {
        const Tape bars{flat(0, 10), flat(1, 10), bar(2, 10, high, low, 10), flat(3, 10)};
        return pine(name, side, plan, bars, {{10, 10, from_prices(top, bottom)}});
    };
    // Recorded on TradingView (2026-12-13): both extremes mark at the nearest
    // tick. An exact half goes up, including at the low.
    failed += !held("below half", 11.0625, 8.8125, 11, 8.75);
    failed += !held("above half", 11.1875, 8.9375, 11.25, 9);
    failed += !held("on half", 11.125, 8.875, 11.25, 9);
    // Recorded on TradingView: the quotient just below the half goes down.
    // The low divides to an exact half. No decimal correction on either.
    failed += !held("cent halves", 10.165, 9.875, 1016 * 0.01, 988 * 0.01,
                    {Order::Hold, missing, 0, false, 0.01});
    // expectation corrected: 11.5 -> 11.25, because the high keeps the quarter tick.
    failed += !held("tick bands", 11.25, 9.6875, 11.25, 9.75, {Order::Bands});

    const auto p = [side](double move) { return 10 + side * move; };
    const auto leg = [&](double best, double worst) {
        return path(2, side, 10, p(best), p(worst), 10);
    };
    const auto through = [&](Bar second) {
        return Tape{flat(0, 10), flat(1, 10), second, flat(3, 10)};
    };
    // Recorded on TradingView: the trigger marks at the working tick,
    // including when the submitted stop lies between ticks.
    const std::vector<Want> stopped{{10, p(-1), {0, 1}}, {10, 10, {0, 1}}};
    failed += !pine("stop", side, {Order::Stop, p(-1), 0, true}, through(leg(0, -1)), stopped);
    failed += !pine("limit", side, {Order::Limit, p(1), 0, true}, through(leg(1, 0)),
                    {{10, p(1), {1, 0}}, {10, 10, {1, 0}}});
    failed += !pine("between ticks stop", side, {Order::Stop, p(-0.9375), 0, true},
                    through(leg(0, -0.9375)), stopped);
    // Derived, not measured: the first lot sees the second stop's tick,
    // and the new lot sees none of the path before it.
    failed += !pine("second stop", side, {Order::Add, p(0.9375)}, through(leg(0.9375, 0)),
                    {{10, 10, {1, 0}}, {p(1), 10, {0, 1}}});

    // Recorded on TradingView: the open before the first turn counts
    // even when the stop closes the lot before that turn.
    const auto gap = path(2, side, p(2), p(6), p(-1.25), 10);
    failed += !pine("gain at open", side, {Order::Stop, p(-1)}, through(gap),
                    {{10, p(-1), {2, 1}}});
    // Derived, not measured: the mirror loses at the open, then hits a limit.
    failed += !pine("loss at open", side, {Order::Limit, p(1)},
                    through(path(2, side, p(-2), p(1.25), p(-6), 10)),
                    {{10, p(1), {1, 2}}});
    // Derived, not measured: a stop filled at the open misses both turns.
    failed += !pine("exit at open", side, {Order::Stop, p(-1)},
                    {flat(0, 10), path(1, side, 10, p(0.0625), 10, 10),
                     path(2, side, p(-2.0625), p(4), p(-4), 10), flat(3, 10)},
                    {{10, p(-2), {0, 2}}});
    // Derived, not measured: neither the signal bar nor a turn ahead of
    // a stop entry belongs to the trade.
    failed += !pine("opens at open", side, {},
                    {bar(0, 10, 17, 3, 10), path(1, side, 10, p(1.1875), 10, 10),
                     flat(2, 10), flat(3, 10)}, {{10, 10, {1.25, 0}}});
    failed += !pine("opens on path", side, {Order::EnterStop, p(1)},
                    {flat(0, 10), path(1, side, 10, p(2.0625), p(-1), p(2)),
                     flat(2, p(2)), flat(3, p(2))}, {{p(1), p(2), {1, 0}}});
    // Derived, not measured: whole ticks, one bar and several bars.
    failed += !pine("one bar", side, {Order::Bracket, p(1)},
                    {flat(0, 10), path(1, side, 10, p(2), p(-3), 10), flat(2, 10)},
                    {{10, p(1), {1, 0}}});
    failed += !held("several bars", 11.25, 9, 11.25, 9);

    // expectation corrected: 11.25 and 9 -> 11.125 and 8.875, because a program's
    // account sees both turns as they are, under every price grid
    // (docs/pages/native-engine.md, "Price grid"), as in version 1.16.0.
    const auto raw = NativePriceGrid::None;
    const auto corners = through(bar(2, 10, 11.125, 8.875, 10));
    failed += !native("raw corners", side, raw, corners, {{10, 10, from_prices(11.125, 8.875)}});
    failed += !native("raw open", side, raw, through(gap), {{10, p(-1), {2, 1}}}, true);
    failed += !native("native grid", side, NativePriceGrid::QuantizeFillsAndTriggers, corners,
                      {{10, 10, from_prices(11.125, 8.875)}});
    return failed;
}

int fills(int side) {
    int failed = 0;
    const auto p = [side](double move) { return 10 + side * move; };
    // Recorded on TradingView: the opening print counts for the new lot.
    // Only the fill carries slippage. The path reaches the limit first.
    failed += !pine("market entry", side, {Order::Bracket, p(2), 2},
                    {flat(0, 10), path(1, side, 10, p(3), 10, p(3)), flat(2, p(3))},
                    {{p(0.5), p(2), {1.5, 0.5}}});
    // expectation corrected: 0.5 -> 0, because the crossing is between points;
    // derived from the rule; the old value had no TradingView reading.
    failed += !pine("stop entry", side, {Order::EnterStop, 10, 2},
                    {flat(0, p(-1)), path(1, side, p(-1), p(3), p(-2), p(3)),
                     flat(2, p(3)), flat(3, p(3))}, {{p(0.5), p(2.5), {2.5, 0}}});
    // Recorded on TradingView: the limit entry has no slippage loss.
    failed += !pine("limit entry", side, {Order::EnterLimit, 10, 2},
                    {flat(0, p(1)), path(1, side, p(1), p(3), 10, p(3)),
                     flat(2, p(3)), flat(3, p(3))}, {{10, p(2.5), {3, 0}}});

    // Recorded on TradingView: the units left after a stop see the
    // slipped exit fill even though the bar turns at the stop level.
    failed += !pine("partial stop", side, {Order::Stop, p(-1), 2, true},
                    {flat(0, 10), flat(1, 10), path(2, side, 10, 10, p(-1), 10), flat(3, p(2))},
                    {{p(0.5), p(-1.5), {0, 2}}, {p(0.5), p(1.5), {1, 2}}});
    // Derived, not measured: with no slippage the opening stop fill and
    // the bar's worst print coincide.
    failed += !pine("partial at open", side, {Order::Stop, p(-1), 0, true},
                    {flat(0, 10), path(1, side, 10, 10, p(-1), 10),
                     flat(2, p(-1)), flat(3, p(2))},
                    {{10, p(-1), {0, 1}}, {10, p(2), {2, 1}}});
    // Recorded on TradingView: the earlier lot sees the fill of the
    // later entry, including slippage.
    failed += !pine("market add", side, {Order::Add, missing, 2},
                    {flat(0, 10), flat(1, 10), path(2, side, p(3), p(3), p(1), p(1)),
                     flat(3, p(1.5))},
                    {{p(0.5), p(1), {3, 0.5}}, {p(3.5), p(1), {0, 2.5}}});

    // Recorded on TradingView: the remaining position sees the margin
    // call's fill price, including slippage.
    // With 502 at half margin the two units need 500 at entry. At the
    // adverse turn equity is 493 (494 without slippage), against 496
    // long or 504 short. The deficit is less than one unit's margin.
    const double turn = 500 - side * 4;
    const Tape margin{flat(0, 500), flat(1, 500), path(2, side, 500, 500, turn, 500),
                      flat(3, 500 + side * 4)};
    for (int slip : {0, 2}) {
        const double cost = slip * 0.25;
        const double entry = 500 + side * cost;
        const double loss = 4 + 2 * cost;
        failed += !pine(slip ? "slipped call" : "call", side, {Order::Margin, missing, slip}, margin,
                        {{entry, turn - side * cost, {0, loss}},
                         {entry, 500 + side * (4 - cost), {4 - 2 * cost, loss}}});
    }

    // Without a price grid nothing goes on a tick: "Every booked price is the raw modeled
    // one plus the slippage" (docs/pages/native-engine.md, "Price grid"). The opening moves
    // 1.0625 against the position, and the sale or purchase there costs two ticks more. The
    // unit that is left sees that fill as well.
    // expectation corrected: closed 1.5 away with a loss of 2 -> 1.5625 and 2.0625, because
    // of that sentence.
    failed += !native("declared reduction", side, NativePriceGrid::None,
                      {flat(0, 10), flat(1, 10), flat(2, p(-1.0625)), flat(3, p(2))},
                      {{p(0.5), p(-1.5625), {0, 2.0625}}, {p(0.5), p(1.5), {1, 2.0625}}},
                      false, 2);
    return failed;
}
} // namespace

int main() {
    std::cerr << std::setprecision(17);
    int failed = 0;
    for (int side : {1, -1}) {
        failed += prints(side);
        failed += fills(side);
    }
    std::cout << "trade excursions: " << failed << " failed\n";
    return failed == 0 ? 0 : 1;
}
