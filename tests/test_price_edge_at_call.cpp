// A script's call must fit both the rounded cost and the price of its tick.
// A program's order is asked at its fill, for its cost alone, and keeps every
// digit of it. Cut a requested size by its decimal digits and keep all digits
// of equity.
#include <pineforge/source/pine_strategy_host.hpp>

#include "native_current_fixture.hpp"

#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
namespace no = native_order;
constexpr double none = std::numeric_limits<double>::quiet_NaN();

enum class Route { Entry, Plain, Transaction, Cash, Share, Undeclared };
struct Row {
    const char* name;
    double tick, print, capital, margin;
    double step, requested; // A program declares no step of zero.
    double units, price; // Zero units means refusal: there must be no fill price.
    double fee = 0;
    Route route = Route::Entry;
    bool limit = false;
    bool buy = true;

    int call_bar() const { return fee ? 3 : 0; }
    double signed_units() const { return buy ? units : -units; }
    double equity() const { return capital - 2 * fee; }
};

struct Fill {
    std::string id;
    int bar;
    double opened, closed, price;
    NativePathPhase phase;
};

struct Observation {
    double equity = none;
    int pending = -1;
    std::vector<Fill> fills;

    void record(const no::ExecutionAppliedEvent& event) {
        fills.push_back({event.request().label, event.interval_index(), event.opened_units,
                         event.closed_units, event.resolved_price, event.cursor.point.path_phase});
    }
};

class Script final : public source::PineStrategyHost {
public:
    Script(const Row& row, Observation& result) : row_(row), result_(result) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = row.capital;
        config.margin_long = config.margin_short = row.margin;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = row.fee;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(row.tick);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", row.step);
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (row_.fee && bar == 0) strategy_entry("seed", true, none, none, 1);
        if (row_.fee && bar == 1) strategy_close_all();
        if (bar != row_.call_bar()) return;
        result_.equity = current_equity();
        if (row_.route == Route::Plain)
            strategy_order("probe", row_.buy, row_.requested);
        else
            strategy_entry("probe", row_.buy, row_.limit ? row_.print : none, none, row_.requested);
        result_.pending = pending_order_count();
    }

    void on_native_applied_event(const no::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        result_.record(event);
    }

private:
    const Row& row_;
    Observation& result_;
};

no::Request request(const Row& row) {
    const auto side = row.buy ? no::Side::Long : no::Side::Short;
    if (row.route == Route::Cash)
        return {no::Sized{side, no::CashValue{row.requested}, no::SizeTime::AtAcceptance}, "probe", ""};
    if (row.route == Route::Share)
        return {no::Sized{side, no::EquityFraction{1}, no::SizeTime::AtMatch}, "probe", ""};
    auto order = r4_test::tx(row.buy ? row.requested : -row.requested, "probe");
    if (row.limit) order.trigger = no::Limit{row.print};
    return order;
}

template<class Host>
bool compare(const std::string& name, const Row& row, const Host& host, const Observation& got,
             int pending) {
    const int bars = row.call_bar() + 2;
    const int trades = row.fee ? 1 : 0;
    if (host.last_run_status() || !host.last_error().empty() || host.script_bars_processed() != bars
        || got.pending < 0 || got.equity != row.equity() || host.trade_count() != trades) {
        std::fprintf(stderr, "%s NOT COMPARED: status %d/0 error '%s'/'' bars %lld/%d "
                     "pending %d/observed equity %a/%a trades %d/%d\n", name.c_str(),
                     host.last_run_status(), host.last_error().c_str(),
                     static_cast<long long>(host.script_bars_processed()), bars,
                     got.pending, got.equity, row.equity(), host.trade_count(), trades);
        return false;
    }
    const int admitted = row.units != 0;
    const std::size_t count = 2 * trades + admitted;
    const double position = host.physical_position().signed_units;
    if (got.pending != pending || got.fills.size() != count || position != row.signed_units()) {
        std::fprintf(stderr, "%s FAIL: pending at call %d/%d fills %zu/%zu position %a/%a; "
                     "fill details NOT COMPARED\n", name.c_str(), got.pending, pending,
                     got.fills.size(), count, position, row.signed_units());
        return false;
    }
    if (row.fee) {
        const auto& in = got.fills[0];
        const auto& out = got.fills[1];
        if (in.bar != 1 || out.bar != 2 || in.opened != 1 || out.closed != 1
            || in.price != 1 || out.price != 1) {
            std::fprintf(stderr, "%s NOT COMPARED: seed bars %d/1 %d/2 units %g/1 %g/1 "
                         "prices %a/1 %a/1\n", name.c_str(), in.bar, out.bar,
                         in.opened, out.closed, in.price, out.price);
            return false;
        }
    }
    if (!admitted) return true;
    const auto& fill = got.fills.back();
    if (fill.id == "probe" && fill.bar == bars - 1 && fill.phase == NativePathPhase::Open
        && fill.opened == row.signed_units() && fill.closed == 0 && fill.price == row.price)
        return true;
    std::fprintf(stderr, "%s FAIL: id %s/probe bar %d/%d open %d/1 units %a/%a "
                 "closed %g/0 price %a/%a\n", name.c_str(), fill.id.c_str(), fill.bar, bars - 1,
                 int(fill.phase == NativePathPhase::Open), fill.opened, row.signed_units(),
                 fill.closed, fill.price, row.price);
    return false;
}

bool play(const Row& row, bool off_grid = false) {
    const char* route = row.route == Route::Plain ? "script plain" :
                        row.route == Route::Entry ? "script entry" :
                        row.route == Route::Cash ? "native cash" :
                        row.route == Route::Share ? "native share" :
                        row.route == Route::Undeclared ? "native undeclared" : "native transaction";
    const std::string name = std::string(row.name) + " " + route
        + (row.buy ? " buy" : " sell") + (row.limit ? " limit " : " market ")
        + std::to_string(int(row.margin)) + "%";
    std::vector<Bar> bars;
    const int count = row.call_bar() + 2;
    for (int i = 0; i < count; ++i) {
        const double p = i < row.call_bar() ? 1 : row.print;
        bars.push_back({p, p, p, p, 1, r4_test::T + i * 60'000});
    }
    Observation got;
    if (row.route == Route::Entry || row.route == Route::Plain) {
        Script host(row, got);
        host.run(bars.data(), count, "1", "1");
        return compare(name, row, host, got, row.units != 0);
    }

    r4_test::Host host;
    auto spec = r4_test::spec("price-edge", row.fee);
    spec.initial_capital = row.capital;
    spec.initial_margin_fraction = row.margin / 100;
    spec.price_tick = row.tick;
    if (row.route != Route::Undeclared && row.step) spec.quantity_grid = row.step;
    spec.close_execution = NativeCloseExecution::NextEligiblePoint;
    const auto setup = host.configure_native(spec);
    if (setup.status != NativeSetupStatus::Applied) {
        std::fprintf(stderr, "%s NOT COMPARED: setup %d/%d\n", name.c_str(),
                     int(setup.status), int(NativeSetupStatus::Applied));
        return false;
    }
    host.notification = [&](auto&, const auto& fill) { got.record(fill); };
    bool valid = true;
    host.calculation = [&](r4_test::Host& h) {
        const int bar = h.calculations - 1;
        if (row.fee && bar == 0) h.submit(r4_test::tx(1, "seed"));
        if (row.fee && bar == 1) h.submit(r4_test::flat());
        if (bar != row.call_bar()) return;
        got.equity = h.native_marked_equity(row.print);
        const auto result = h.submit(request(row));
        got.pending = int(result.handle.has_value());
        // expectation corrected: an order beyond the money: refused at the call
        // -> working, and refused at its fill, because a stated size is asked
        // for its money there (docs/pages/native-engine.md, "Opening
        // admission", and 1.16.0).
        const auto status = off_grid ? no::SubmitStatus::Rejected : no::SubmitStatus::Accepted;
        const int reason = off_grid ? int(no::RequestRejectReason::OffGrid) : -1;
        const int given = result.reason ? int(*result.reason) : -1;
        if (result.status != status || given != reason) {
            std::fprintf(stderr, "%s FAIL: submit %d/%d reason %d/%d (-1 means none)\n",
                         name.c_str(), int(result.status), int(status), given, reason);
            valid = false;
        }
    };
    host.run(bars.data(), count);
    const auto refused = r4_test::events<no::MatchRejectedEvent>(host);
    const std::size_t beyond = !row.units && !off_grid;
    if (refused.size() != beyond
        || (beyond && refused.front().reason != no::MatchRejectReason::InitialMargin)) {
        std::fprintf(stderr, "%s FAIL: refused fills %zu/%zu reason %d/%d\n", name.c_str(),
                     refused.size(), beyond, refused.empty() ? -1 : int(refused.front().reason),
                     int(no::MatchRejectReason::InitialMargin));
        valid = false;
    }
    return compare(name, row, host, got, !off_grid) && valid;
}

// The script's row, then the program's: one unit at the quote if it is paid.
bool both(Row row, bool paid, double quote) {
    const bool script = play(row);
    row.route = Route::Transaction;
    row.units = paid;
    row.price = paid ? quote : none;
    return play(row) && script;
}

struct Pair {
    const char* name;
    double tick;
    int count;
    double decimal, product;
    bool fits_at_tie;
};

// One unit, no slippage. The market and the at-market limit of a script quote
// the same tick. A program without a grid quotes D itself.
// expectation corrected: the program's price: the tick product -> D, because
// `None` rounds nothing (docs/pages/native-engine.md, "Price grid"), as in 1.16.0.
// The cost is D at full margin, D/2 at half, rounded or not.
// One bit short fails cost. At equality and one bit over, rounding the
// budget divided by the rate still gives D. Only a quote <= D fits a script.
// expectation corrected: the program's fill at equality and one bit over, for
// the first three pairs: refused -> filled, because it is asked for its cost
// only (docs/pages/native-engine.md, "Opening admission").
constexpr Pair pairs[] = {
    // tick × count        D (written price)       quote (tick product)
    {"P1", .1,   3, 0x1.3333333333333p-2, 0x1.3333333333334p-2, false}, // .30
    {"P2", .2,   7, 0x1.6666666666666p+0, 0x1.6666666666667p+0, false}, // 1.40
    {"P3", .01, 57, 0x1.23d70a3d70a3dp-1, 0x1.23d70a3d70a3ep-1, false}, // .57
    {"P4", .3,   3, 0x1.ccccccccccccdp-1, 0x1.cccccccccccccp-1, true},  // .90
};

bool prices(const Pair& p) {
    const double actual = p.count * p.tick;
    const double adjacent = std::nextafter(p.decimal, p.fits_at_tie ? 0.0 : 2.0);
    if (actual != p.product || adjacent != p.product) {
        std::fprintf(stderr, "%s NOT COMPARED: product %a/%a adjacent %a/%a\n",
                     p.name, actual, p.product, adjacent, p.product);
        return false;
    }
    bool ok = true;
    for (double margin : {100., 50.}) {
        const double cost = margin == 100 ? p.decimal : p.decimal / 2;
        for (int bit : {-1, 0, 1}) {
            const double capital = bit == 0 ? cost : std::nextafter(cost, bit < 0 ? 0.0 : 2.0);
            const bool fill = bit >= 0 && p.fits_at_tie;
            const auto name = std::string(p.name) + (bit < 0 ? "-" : bit > 0 ? "+" : "=");
            for (bool buy : {true, false})
                for (bool limit : {false, true})
                    ok &= both({name.c_str(), p.tick, p.decimal, capital, margin, 1, 1,
                                fill ? 1. : 0., fill ? p.product : none, 0, Route::Entry, limit, buy},
                               bit >= 0, p.decimal);
        }
    }
    return ok;
}

enum class Size { Below, Above, Between };
struct Cut {
    const char* name;
    double step, scale, requested;
    int steps, hundred_millionths;
    Size kind;
};

// The first two requests in each group name whole steps. Their doubles
// straddle their respective decimal values. The third would round up.
constexpr Cut cuts[] = {
    {"S1", .1,   10, .3,      3, 30'000'000, Size::Below},   // .3 / .1 = 3, binary floor 2
    {"S2", .1,   10, .4,      4, 40'000'000, Size::Above},   // .4 / .1 = 4
    {"S3", .1,   10, .38,     3, 30'000'000, Size::Between}, // 3.8 -> 3, nearest 4
    {"S4", .001, 1e3, .043,  43,  4'300'000, Size::Below},   // .043 / .001 = 43, binary floor 42
    {"S5", .001, 1e3, .017,  17,  1'700'000, Size::Above},   // .017 / .001 = 17
    {"S6", .001, 1e3, .04375, 43, 4'300'000, Size::Between}, // 43.75 -> 43, nearest 44
    {"S7", 1e-8, 1e8, 3e-8,   3,          3, Size::Below},   // 3e-8 / 1e-8 = 3, binary floor 2
    {"S8", 1e-8, 1e8, 7e-8,   7,          7, Size::Above},   // 7e-8 / 1e-8 = 7
    {"S9", 1e-8, 1e8, 3.75e-8, 3,         3, Size::Between}, // 3.75 -> 3, nearest 4
};

bool sizes(const Cut& c) {
    // One rounding keeps the sign that multiplying first would erase.
    const double error = std::fma(c.requested, c.scale, -c.steps);
    const double ratio = c.requested / c.step;
    const bool between = c.kind == Size::Between;
    const bool below = c.kind == Size::Below;
    if (!between) {
        const double other = std::nextafter(c.requested, below ? 1.0 : 0.0);
        const double across = std::fma(other, c.scale, -c.steps);
        if (below ? across <= 0 : across >= 0) {
            std::fprintf(stderr, "%s NOT COMPARED: adjacent scaled error %a/%s\n",
                         c.name, across, below ? "positive" : "negative");
            return false;
        }
    }
    if ((below ? error >= 0 : error <= 0) || std::floor(ratio) != c.steps - below
        || std::round(ratio) != c.steps + between) {
        std::fprintf(stderr, "%s NOT COMPARED: scaled error %a/%s floor %.0f/%d nearest %.0f/%d\n",
                     c.name, error, below ? "negative" : "positive", std::floor(ratio),
                     c.steps - below, std::round(ratio), c.steps + between);
        return false;
    }
    Row row{c.name, 1, 1, 10, 100, c.step, c.requested, c.hundred_millionths * 1e-8, 1};
    bool ok = play(row);
    // expectation corrected: a program's units: the count times 1e-8 -> the count
    // divided by 1e8, because without ten digits a size reads as the double next to
    // its decimal (docs/pages/native-engine.md, "How the account reckons").
    row.units = c.hundred_millionths / 1e8;
    if (c.step == 1e-8) {
        row.route = Route::Undeclared;
        ok &= play(row);
    }
    // At unit price a cash request buys exactly the stated decimal before
    // the cut. A declared native grid instead checks explicit units as given.
    row.route = Route::Cash;
    ok &= play(row);
    row.route = Route::Transaction;
    // Rule 18 checks the literal for admission, then reports the same
    // whole count as the cash order. Only a size between steps is refused.
    if (between) {
        row.units = 0;
        row.price = none;
    }
    ok &= play(row, between);
    return ok;
}

bool fees() {
    // Buy and sell one at 1. Only the two fees change equity. One unit
    // at full margin costs the tick price, for a script rounded to ten digits.
    constexpr double tick = 1. / 512;
    bool ok = true;
    for (bool buy : {true, false}) {
        for (auto route : {Route::Entry, Route::Plain, Route::Transaction}) {
            // 1024 - 2/512 = 1023.99609375 < 1023.998047 < 1024.00.
            ok &= play({"E1", tick, 1024 - tick, 1024, 100, 1, 1, 0, none,
                        tick, route, false, buy});
            // 1024.00 < 1024.001953 < 1024 + 4/512 - 2/512 = 1024.00390625.
            ok &= play({"E2", tick, 1024 + tick, 1024 + 4 * tick, 100, 1, 1, 1,
                        1024 + tick, tick, route, false, buy});
            // Even a ten-digit display hides the shortage:
            // 1024 - 2 * .000000125 = 1023.99999975 < 1024.
            ok &= play({"E3", 1, 1024, 1024, 100, 1, 1, 0, none,
                        .000000125, route, false, buy});
        }
    }
    return ok;
}

// An order that uses up the whole account. 10123.456789012 at 100 a unit buys
// 101.23456789, and they cost 10123.456789. A script rounds that to ten digits,
// 10123.45679, and it is more than there is.
//
// 3.3 divided by 1.1 is 2.9999999999999996, a count of steps by all but its
// last bits, so it is 3. Three units cost 3.3000000000000003. The money that
// bought them still reaches; three units that the order names itself do not fit.
bool everything() {
    constexpr double all = 10123.456789012;
    bool ok = true;
    for (bool buy : {true, false}) {
        for (auto route : {Route::Entry, Route::Plain})
            ok &= play({"A1", .01, 100, all, 100, 1e-8, 101.23456789, 0, none, 0, route, false, buy});
        for (auto route : {Route::Cash, Route::Share}) {
            ok &= play({"A1", .01, 100, all, 100, 0, all, 101.23456789, 100, 0, route, false, buy});
            ok &= play({"A2", .1, 1.1, 3.3, 100, 0, 3.3, 3, 1.1, 0, route, false, buy});
        }
        ok &= play({"A3", .1, 1.1, 3.3, 100, 1, 3, 0, none, 0, Route::Transaction, false, buy});
    }
    return ok;
}
} // namespace

int main() {
    bool ok = true;
    for (const auto& pair : pairs) ok &= prices(pair);
    for (const auto& cut : cuts) ok &= sizes(cut);
    ok &= fees();
    ok &= everything();
    return ok ? 0 : 1;
}
