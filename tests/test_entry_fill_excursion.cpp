#include <pineforge/native_host.hpp>

#include <cstdint>
#include <iostream>
#include <limits>
#include <vector>

namespace {
using namespace pineforge;
namespace no = pineforge::native_order;

constexpr double tick = 0.5;
constexpr double units = 3;
constexpr double level = 32;

enum class Entry { Market, Crossing, Turn, Close, Refill };
enum class Exit { Market, PartialStop, Touch };

struct Row {
    double qty, exit, up, down;
};

class Book final : public NativeStrategyHost {
public:
    Book(int side, Entry entry, Exit exit) : side_(side), entry_(entry), exit_(exit) {}

    void on_native_bar(const Bar&, const NativeDecisionContext& context) override {
        const int i = context.coordinate.interval_index;
        if (i == (entry_ == Entry::Close ? 1 : 0)) {
            if (entry_ == Entry::Refill) {
                (void)submit({no::Transact{side_ * 1.0}, "limit", "", no::Limit{level}});
                (void)submit({no::Transact{side_ * 2.0}, "waiting", "", no::Limit{level, true}});
                return;
            }
            no::Request order{no::Transact{side_ * units}, "entry", ""};
            if (entry_ == Entry::Crossing || entry_ == Entry::Turn) order.trigger = no::Stop{level};
            (void)submit(order);
        }
        if (i == 1 && exit_ == Exit::PartialStop)
            (void)submit({no::Reduce{no::ExplicitUnits{1}}, "reduce", "", no::Stop{level}});
        if (i == 1 && exit_ == Exit::Touch)
            (void)submit({no::Flatten{}, "touch", "", no::Limit{level + side_ * 6 * tick, true}});
        if (i == 2 && exit_ != Exit::Touch) (void)submit({no::Flatten{}, "exit", ""});
    }

    void on_native_recalculate(const Bar& bar, const NativeDecisionContext& ctx,
                               NativeCalculationReason reason,
                               const no::ExecutionAppliedEvent*) override {
        if (reason == NativeCalculationReason::BarClose) return on_native_bar(bar, ctx);
        // Source: derived: rules :62,67-69,74,150,247, the one calculation sees 1 + 2 units before the add.
        if (entry_ == Entry::Refill && physical_position().signed_units == side_ * units) {
            const auto add = submit({no::Transact{side_ * units}, "add", ""});
            if (add.handle) (void)execute_current({*add.handle});
        }
    }

    void on_native_applied(const no::ExecutionAppliedEvent& event,
                           const NativeDecisionContext&) override {
        if (event.opened_units == 0 || event.request().label == "waiting") return;
        const auto& cursor = event.cursor;
        if (event.raw_price != level) return;
        switch (entry_) {
        case Entry::Market: entry_ok = cursor.point.path_phase == NativePathPhase::Open; break;
        case Entry::Crossing: entry_ok = cursor.t > 0 && cursor.t < 1; break;
        case Entry::Turn: entry_ok = cursor.t == 1; break;
        case Entry::Close:
            entry_ok = cursor.point.provenance == NativePriceProvenance::AfterCalculationClose;
            break;
        case Entry::Refill:
            entry_ok = cursor.point.provenance == NativePriceProvenance::CurrentExecution;
            break;
        }
    }

    bool entry_ok = false;

private:
    int side_;
    Entry entry_;
    Exit exit_;
};

NativeRunSpec setup() {
    NativeRunSpec spec;
    spec.identity = {"entry-fill-excursion", 1};
    spec.input_tf = spec.script_tf = "1";
    spec.tickerid = "TEST:ENTRY";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.initial_capital = 10'000;
    spec.point_value = spec.account_fx = 1;
    // A raw touch at a turn stays at the endpoint rather than the earlier
    // half-tick boundary.
    spec.price_tick = tick;
    spec.price_grid = NativePriceGrid::QuantizeFills;
    spec.slippage_ticks = 1;
    spec.fee_value = 0;
    return spec;
}

constexpr std::int64_t start = 1'728'000'000'000;

bool check(const char* name, int side, Entry entry, Exit exit, const Bar& first,
           const Bar& second, const std::vector<Row>& expected,
           NativePriceGrid grid = NativePriceGrid::QuantizeFills) {
    auto spec = setup();
    spec.price_grid = grid;
    if (entry == Entry::Close) spec.close_execution = NativeCloseExecution::AfterCalculation;
    if (entry == Entry::Refill) spec.calculation = NativeCalculationTrigger::BarCloseAndFills;
    const double signal = level - side * 2 * tick;
    // Neither extreme after the last exit can belong to the trade.
    Bar bars[] = {
        {signal, signal, signal, signal, 1, start}, first, second,
        {level + side * 3 * tick, level + 12, level - 12, level, 1, start + 180'000},
    };
    bars[1].timestamp = start + 60'000;
    bars[2].timestamp = start + 120'000;
    Book book(side, entry, exit);
    const bool ready = book.configure_native(spec).status == NativeSetupStatus::Applied;
    if (ready) book.run(bars, 4);
    const bool done = book.native_state().kind == NativeLifecycleKind::Completed;
    if (!ready || !done || !book.last_error().empty() || !book.entry_ok
        || book.trade_count() != static_cast<int>(expected.size())) {
        std::cerr << "FAIL " << name << " side=" << side
                  << " NOT COMPARED: configured " << ready << "/1 completed " << done
                  << "/1 error '" << book.last_error() << "'/'' entry location "
                  << book.entry_ok << "/1 trades " << book.trade_count() << '/' << expected.size() << '\n';
        return false;
    }

    bool ok = true;
    for (int i = 0; i < book.trade_count(); ++i) {
        // expectation corrected: 32 -> 32 plus one adverse tick for the
        // waiting limit, because only the first limit protects its price.
        const double paid = entry == Entry::Refill && i == 0 ? level : level + side * tick;
        const auto row = book.get_trade(i);
        const auto& want = expected[static_cast<std::size_t>(i)];
        if (row.is_long == (side > 0) && row.qty == want.qty && row.commission == 0
            && row.entry_bar_index == 1 && row.entry_price == paid && row.exit_price == want.exit
            && row.max_runup == want.up && row.max_drawdown == want.down)
            continue;
        std::cerr << "FAIL " << name << " side=" << side << " row " << i
                  << " long " << row.is_long << '/' << (side > 0) << " units " << row.qty << '/'
                  << want.qty << " commission " << row.commission << "/0 entry bar " << row.entry_bar_index
                  << "/1 entry " << row.entry_price << '/' << paid << " exit " << row.exit_price
                  << '/' << want.exit
                  << " run-up " << row.max_runup << '/' << want.up << " drawdown "
                  << row.max_drawdown << '/' << want.down << '\n';
        ok = false;
    }
    return ok;
}

bool rounded_stop_at_turn() {
    struct AtTurn final : NativeStrategyHost {
        int fills = 0;
        NativePathPhase phase = NativePathPhase::Open;
        double t = 0, raw = 0, paid = 0;

        void on_native_run_begin() override {
            (void)submit({no::Transact{1}, "entry", "", no::Stop{31.875}});
        }
        void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
        void on_native_applied(const no::ExecutionAppliedEvent& fill,
                               const NativeDecisionContext&) override {
            ++fills;
            phase = fill.cursor.point.path_phase;
            t = fill.cursor.t;
            raw = fill.raw_price;
            paid = fill.resolved_price;
        }
    } host;
    auto spec = setup();
    spec.price_grid = NativePriceGrid::QuantizeFillsAndTriggers;
    // The high ends exactly at the half-up boundary for 32.00.
    const Bar bar{31, 31.75, 30.5, 31.5, 1, start};
    const bool ready = host.configure_native(spec).status == NativeSetupStatus::Applied;
    if (ready) host.run(&bar, 1);
    const bool done = host.native_state().kind == NativeLifecycleKind::Completed;
    if (!ready || !done || !host.last_error().empty() || host.fills != 1) {
        std::cerr << "FAIL rounded stop NOT COMPARED: configured " << ready << "/1 completed "
                  << done << "/1 error '" << host.last_error() << "'/'' fills " << host.fills << "/1\n";
        return false;
    }
    const bool at_high = host.phase == NativePathPhase::High;
    // derived from the declared-tick rule: 31.75 reaches the 32 stop at
    // the high. One tick of slippage takes the fill to 32.50.
    if (at_high && host.t == 1 && host.raw == 32 && host.paid == 32.50) return true;
    std::cerr << "FAIL rounded stop at high " << at_high << "/1 t " << host.t
              << "/1 stop " << host.raw << "/32 fill " << host.paid << "/32.5\n";
    return false;
}

// "What it sends trades by the same second rounds."
// The low has a second round even when no fill preceded its calculation.
bool market_at_the_low(bool exact) {
    struct AtLow : NativeStrategyHost {
        std::vector<double> prices;
        std::vector<NativeCalculationReason> reasons;
        void on_native_recalculate(const Bar&, const NativeDecisionContext& ctx,
                                   NativeCalculationReason reason,
                                   const no::ExecutionAppliedEvent*) override {
            reasons.push_back(reason);
            if (reason == NativeCalculationReason::Tick
                && ctx.coordinate.path_phase == NativePathPhase::Low)
                (void)submit({no::Transact{2}, "entry", ""});
        }
        void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
        void on_native_applied(const no::ExecutionAppliedEvent& fill,
                               const NativeDecisionContext&) override {
            prices.push_back(fill.resolved_price);
        }
    } host;
    const Bar bar{32, 34, 31, 33, 1, start};
    auto config = setup();
    config.calculation = NativeCalculationTrigger::EveryModeledPoint;
    config.exact_waypoint_execution = exact;
    if (host.configure_native(config).status != NativeSetupStatus::Applied) {
        std::cerr << "stretch collection NOT COMPARED: setup refused, expected applied\n";
        return false;
    }
    host.run(&bar, 1);
    if (host.native_state().kind != NativeLifecycleKind::Completed || host.prices.size() != 1) {
        std::cerr << "stretch collection NOT COMPARED: expected completed with 1 fill, got "
                  << host.prices.size() << " fills and '" << host.last_error() << "'\n";
        return false;
    }
    // The next leg starts at 31 and ends at 34. The buy pays half a point.
    const double expected_price = exact ? 34.5 : 31.5;
    using Reason = NativeCalculationReason;
    const std::vector<Reason> expected{Reason::Tick, Reason::Tick, Reason::Tick, Reason::BarClose};
    if (host.reasons == expected && host.prices[0] == expected_price
        && host.physical_position().signed_units == 2) return true;
    std::cerr << "stretch collection FAIL: expected 2 at " << expected_price << ", got "
              << host.physical_position().signed_units << " at " << host.prices[0] << '\n';
    return false;
}

class Reversal final : public NativeStrategyHost {
public:
    explicit Reversal(int side) : side_(side) {}

    void on_native_bar(const Bar&, const NativeDecisionContext& ctx) override {
        if (ctx.coordinate.interval_index == 0)
            (void)submit({no::Transact{-1.0 * side_}, "seed", "", no::Stop{level}});
    }

    void on_native_recalculate(const Bar& bar, const NativeDecisionContext& ctx,
                               NativeCalculationReason reason,
                               const no::ExecutionAppliedEvent* cause) override {
        if (reason == NativeCalculationReason::BarClose) {
            on_native_bar(bar, ctx);
        } else if (cause && cause->request().label == "seed") {
            const auto lots = native_open_lots(std::numeric_limits<double>::quiet_NaN());
            if (lots.size() == 1) first_loss = lots.front().adverse_excursion;
            (void)submit({no::Transact{side_ * (units + 1)}, "reverse", ""});
        } else if (cause && cause->request().label == "reverse") {
            at_turn = cause->raw_price == level && cause->cursor.t == 0
                && cause->cursor.point.path_phase == (side_ > 0 ? NativePathPhase::High
                                                                : NativePathPhase::Low);
            (void)submit({no::Flatten{}, "exit", ""});
        }
    }

    double first_loss = std::numeric_limits<double>::quiet_NaN();
    bool at_turn = false;

private:
    int side_;
};

bool after_fill(int side, Bar path) {
    const double signal = path.open;
    path.timestamp = start + 60'000;
    const Bar bars[] = {{signal, signal, signal, signal, 1, start}, path};
    auto spec = setup();
    spec.calculation = NativeCalculationTrigger::BarCloseAndFills;
    Reversal book(side);
    const bool ready = book.configure_native(spec).status == NativeSetupStatus::Applied;
    if (ready) book.run(bars, 2);
    const bool done = book.native_state().kind == NativeLifecycleKind::Completed;
    if (!ready || !done || !book.last_error().empty() || !book.at_turn || book.trade_count() != 2) {
        std::cerr << "FAIL after fill side=" << side << " NOT COMPARED: configured " << ready
                  << "/1 completed " << done << "/1 error '" << book.last_error()
                  << "'/'' entry at turn " << book.at_turn << "/1 trades " << book.trade_count() << "/2\n";
        return false;
    }
    const auto row = book.get_trade(1);
    const double paid = level + side * tick;
    const double exit = level + side * 7 * tick;
    const double up = 7 * tick * units;
    if (book.first_loss == tick && row.entry_bar_index == 1 && row.exit_bar_index == 1
        && row.entry_price == paid && row.exit_price == exit && row.qty == units
        && row.is_long == (side > 0) && row.max_runup == up && row.max_drawdown == 0)
        return true;
    std::cerr << "FAIL after fill side=" << side << " first loss " << book.first_loss << '/' << tick
              << " entry bar " << row.entry_bar_index << "/1 exit bar " << row.exit_bar_index
              << "/1 entry " << row.entry_price << '/' << paid << " exit " << row.exit_price << '/'
              << exit << " units " << row.qty << '/' << units << " long " << row.is_long << '/'
              << (side > 0) << " run-up " << row.max_runup << '/' << up
              << " drawdown " << row.max_drawdown << "/0\n";
    return false;
}
enum class FeePath { Away, RepeatExit, RepeatAdd, Return, Reverse };

class FeeBook final : public NativeStrategyHost {
public:
    FeeBook(double side, FeePath path) : side_(side), path_(path) {}

    void on_native_bar(const Bar&, const NativeDecisionContext& ctx) override {
        const int i = ctx.coordinate.interval_index;
        if (i == 0) {
            if (path_ == FeePath::Reverse)
                (void)submit({no::Transact{-side_}, "seed", ""});
            const double size = path_ == FeePath::Reverse ? 4 : 3;
            (void)submit({no::Transact{side_ * size}, "entry", "", no::Stop{level}});
            if (path_ == FeePath::RepeatAdd)
                (void)submit({no::Transact{side_}, "add", "", no::Stop{level}});
        }
        if (i == 1 && path_ == FeePath::Reverse)
            (void)submit({no::Reduce{no::ExplicitUnits{1}}, "part", ""});
        if (i == (path_ == FeePath::Reverse ? 2 : 1) && path_ != FeePath::RepeatExit)
            (void)submit({no::Flatten{}, "exit", ""});
    }

    void on_native_applied(const no::ExecutionAppliedEvent& event,
                           const NativeDecisionContext&) override {
        if (event.request().label != "entry") return;
        crossed = event.cursor.t > 0 && event.cursor.t < 1;
    }

    void on_native_print_end(const NativeDecisionContext&) override {
        // Close at 32 before the next halt can mark the entry.
        if (path_ != FeePath::RepeatExit || physical_position().signed_units == 0) return;
        const auto close = submit({no::Flatten{}, "exit", ""});
        if (close.handle) (void)execute_current({*close.handle});
    }

    bool crossed = false;

private:
    double side_;
    FeePath path_;
};

bool fees(const char* name, int side, NativeFeeKind kind, FeePath path,
          const std::vector<Row>& expected) {
    auto spec = setup();
    spec.slippage_ticks = 0;
    spec.fee_kind = kind;
    spec.fee_value = kind == NativeFeeKind::Percent ? 3.125 : 3;
    const auto p = [side](double move) { return level + side * move; };
    const double exit = path == FeePath::Return ? level : p(3);
    const Bar bars[] = {
        {p(-2), p(-2), p(-2), p(-2), 1, start},
        {p(-2), p(side > 0 ? 4 : -3), p(side > 0 ? -3 : 4), p(2), 1, start + 60'000},
        {exit, exit, exit, exit, 1, start + 120'000},
        {p(0.5), p(0.5), p(0.5), p(0.5), 1, start + 180'000},
    };
    FeeBook book(side, path);
    const bool ready = book.configure_native(spec).status == NativeSetupStatus::Applied;
    if (ready) book.run(bars, 4);
    const bool done = book.native_state().kind == NativeLifecycleKind::Completed;
    const int first = path == FeePath::Reverse ? 1 : 0;
    const int count = first + static_cast<int>(expected.size());
    if (!ready || !done || !book.last_error().empty() || !book.crossed || book.trade_count() != count) {
        std::cerr << "FAIL " << name << " side=" << side << " fee=" << spec.fee_value
                  << " NOT COMPARED: configured " << ready << "/1 completed " << done
                  << "/1 error '" << book.last_error() << "'/'' crossed " << book.crossed
                  << "/1 trades " << book.trade_count() << '/' << count << '\n';
        return false;
    }
    bool ok = true;
    for (int i = first; i < count; ++i) {
        const auto row = book.get_trade(i);
        const auto& want = expected[static_cast<std::size_t>(i - first)];
        if (row.is_long == (side > 0) && row.entry_price == level && row.exit_price == want.exit
            && row.qty == want.qty && row.commission > 0 && row.max_runup == want.up
            && row.max_drawdown == want.down) continue;
        std::cerr << "FAIL " << name << " side=" << side << " fee=" << spec.fee_value
                  << " row " << i << " long " << row.is_long << '/' << (side > 0)
                  << " entry " << row.entry_price << '/' << level << " exit " << row.exit_price
                  << '/' << want.exit << " units " << row.qty << '/' << want.qty
                  << " commission " << row.commission << "/positive run-up " << row.max_runup
                  << '/' << want.up << " drawdown " << row.max_drawdown << '/' << want.down << '\n';
        ok = false;
    }
    return ok;
}
} // namespace

int main() {
    int failed = 0;
    failed += !rounded_stop_at_turn();
    for (bool exact : {false, true}) failed += !market_at_the_low(exact);
    for (int side : {1, -1}) {
        // Prices are ticks from the entry level, positive in the direction
        // of the trade. The fill is one tick above the level in these units.
        const auto p = [side](int n) { return level + side * n * tick; };
        const auto bar = [&](int open, int best, int worst, int close) {
            return Bar{p(open), p(side > 0 ? best : worst), p(side > 0 ? worst : best),
                       p(close), 1, 0};
        };
        // Derived, not measured: a trade sees each look and each slipped
        // fill while open, including its own exit.
        const Bar hold = bar(3, 4, 3, 3);
        const Bar crossing = bar(-2, 4, -3, 3);
        failed += !check("market at open", side, Entry::Market, Exit::Market,
                         bar(0, 4, 0, 3), hold, {{3, p(2), 4.5, 1.5}});
        failed += !check("market at open without a grid", side, Entry::Market, Exit::Market,
                         bar(0, 4, 0, 3), hold, {{3, p(2), 4.5, 1.5}}, NativePriceGrid::None);
        // Guard: same result before and after this change.
        failed += !check("market at open on the grid", side, Entry::Market, Exit::Market,
                         bar(0, 4, 0, 3), hold, {{3, p(2), 4.5, 1.5}},
                         NativePriceGrid::QuantizeFillsAndTriggers);
        failed += !check("stop at turn", side, Entry::Turn, Exit::Market,
                         bar(-2, 0, -3, 0), hold, {{3, p(2), 4.5, 1.5}});
        failed += !check("stop between turns", side, Entry::Crossing, Exit::Market,
                         crossing, hold, {{3, p(2), 4.5, 0}});
        failed += !check("return to stop at close", side, Entry::Crossing, Exit::Market,
                         bar(-2, 4, -3, 0), hold, {{3, p(2), 4.5, 1.5}});
        // The stop closes one unit at -1. The other two see that fill
        // and the later turn at +7, which the closed unit misses.
        failed += !check("partial stop", side, Entry::Crossing, Exit::PartialStop,
                         crossing, bar(3, 7, 0, 3), {{1, p(-1), 1.5, 1}, {2, p(2), 6, 2}});
        // expectation corrected: 7.5 -> 6, because the fill-through exit
        // gives up one tick at the crossing, leaving (5 - 1) ticks per unit.
        failed += !check("exit between turns", side, Entry::Crossing, Exit::Touch,
                         crossing, bar(3, 8, 3, 8), {{3, p(5), (5 - 1) * tick * units, 0}});
        // Derived, not measured: the closing round gets one more look.
        failed += !check("market at close", side, Entry::Close, Exit::Market,
                         bar(-2, 5, -3, 0), hold, {{3, p(2), 4.5, 1.5}});
        failed += !check("immediate add", side, Entry::Refill, Exit::Market,
                         bar(2, 8, 0, 3), hold,
                         // expectation corrected: 8/0 -> 7/1, because the
                         // waiting pair sees the turn one tick below cost
                         // and the next extreme seven ticks above it.
                         {{1, p(2), 4, 0}, {2, p(2), 2 * 7 * tick, 2 * tick}, {3, p(2), 10.5, 0}});
        // Source: derived: rules :47,67-69,74-75,153,202, the seed loses 0.5 and the reversal gains 3 * 3.5 with no adverse look.
        failed += !after_fill(side, bar(2, 8, 0, 0));

        for (const auto fee : {NativeFeeKind::Percent, NativeFeeKind::CashPerExecution}) {
            // Source: derived: rules :67,200,202,219, the look sees 3.125% of 32 or 3 / 3 = 1 per unit, so 3 * (4 - 1) = 9.
            failed += !fees("away", side, fee, FeePath::Away, {{3, p(6), 9, 0}});
            failed += !fees("exit without a mark", side, fee, FeePath::RepeatExit, {{3, level, 0, 0}});
            const bool flat_fee = fee == NativeFeeKind::CashPerExecution;
            failed += !fees("add at entry", side, fee, FeePath::RepeatAdd,
                            {{3, p(6), 9, 0}, {1, p(6), flat_fee ? 1.0 : 3.0, flat_fee ? 1.0 : 0.0}});
            failed += !fees("return to entry", side, fee, FeePath::Return, {{3, level, 9, 3}});
            // One unit closes and three open. The flat fee is 3 / 4 per unit.
            // The final two exit half a point ahead, short of their entry fee.
            failed += !fees("reverse and split", side, fee, FeePath::Reverse,
                            {{1, p(6), flat_fee ? 3.25 : 3.0, 0},
                             {2, p(1), flat_fee ? 6.5 : 6.0, flat_fee ? 0.5 : 1.0}});
        }
    }
    return failed == 0 ? 0 : 1;
}
