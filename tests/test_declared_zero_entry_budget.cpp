#include "entry_amount_fixture.hpp"
#include "../src/source/order_link_run.hpp"

namespace pineforge::source {
struct OrderLinkTest {
    static order_machine::Ticket place(const OrderLink& link, const char* id, double& units) {
        for (const auto& order : link.run_->machine.orders())
            if (order.terms.key == id) {
                units = order_action::step_units(order.steps, link.run_->market.step);
                return order.place;
            }
        return 0;
    }

    // The live count advances after the fill callback. Check its boundary
    // on a copy at the next calculation, without changing the script's cap.
    static bool counted(const OrderLink& link, int fills) {
        auto risk = link.run_->risk;
        auto limits = risk.limits();
        limits.fills_per_day = fills;
        risk.declare(limits);
        if (!risk.refuses()) return false;
        ++limits.fills_per_day;
        risk.declare(limits);
        return !risk.refuses();
    }
};
} // namespace pineforge::source

namespace {
using namespace entry_amount;

enum class Route { Market, Limit, Stop, AtClose, CloseFirst, EmptyClose, CloseAll,
                   CountedClose, DeferredSell, RearmedBuy, Replacement };
enum class Budget { Zero, Funded, BelowLot };

bool full_close(Route r) {
    return r == Route::CloseFirst || r == Route::EmptyClose || r == Route::CloseAll
        || r == Route::CountedClose;
}

std::vector<Bar> tape(Route r) {
    std::vector<Bar> bars;
    for (int i = 0; i < 6; ++i) {
        double price = full_close(r) ? 80 : 100;
        if (r == Route::Limit && i >= 3) price = 80;
        if (r == Route::Stop && i >= 3) price = 120;
        if (r == Route::Replacement && i >= 3) price = i == 3 ? 94 : 90;
        if (r == Route::DeferredSell) price = i == 1 ? 120 : 80;
        if (r == Route::RearmedBuy && i >= 3) price = 140;
        bars.push_back(flat(i, price));
    }
    if (r == Route::RearmedBuy) bars[2] = bar(2, 100, 126, 95, 110);
    return bars;
}

struct Pending {
    int count = 0;
    std::uint64_t place = 0;
    double qty = missing, units = missing, limit = missing, stop = missing;
};

class Probe final : public Host {
public:
    Probe(Amount a, Route r, Budget b)
        : Host(a, r == Route::AtClose || r == Route::CountedClose), route(r) {
        auto declaration = fixture_configuration();
        declaration.default_qty_type = type(a);
        // Keep the positive control below one step at the limit of 90.
        declaration.default_qty_value = b == Budget::Zero ? 0
            : b == Budget::BelowLot ? (a == Amount::Cash ? 0.005 : 0.000025)
            : (a == Amount::Cash ? 800 : 4);
        configure_pine_strategy(declaration);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 0.0001);
    }

    Pending pending(const char* id) {
        Pending result;
        result.place = source::OrderLinkTest::place(link_, id, result.units);
        for (int i = 0; i < pending_order_count(); ++i) {
            pf_pending_order_v1_t row{};
            if (pending_intent_view().copy_v1(i, &row) != 0) { readable = false; continue; }
            if (std::string(row.id) != id) continue;
            ++result.count;
            result.qty = row.qty;
            result.limit = row.limit_price;
            result.stop = row.stop_price;
        }
        return result;
    }

    void issue(bool buy, double limit = missing, double stop = missing) {
        ++calls;
        strategy_entry("budget", buy, limit, stop);
        at_call = pending("budget");
    }

    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        consecutive &= index == last_bar + 1;
        last_bar = index;
        if (last_bar == 0) {
            // Prove this run can place, read and cancel a real order even when
            // its declaration is zero. Remove it before the scenario starts.
            strategy_entry("witness", true, 20, missing, 1);
            witness = pending("witness");
            strategy_cancel("witness");
            started_flat = pending_order_count() == 0 && physical_position().signed_units == 0;
        }
        if (route == Route::CountedClose) {
            set_pine_risk_max_intraday_filled_orders(20);
            if (last_bar == 2) seed_counted = source::OrderLinkTest::counted(link_, 1);
            if (last_bar == 3) turn_counted = source::OrderLinkTest::counted(link_, 2);
        }
        if (last_bar == 1) {
            if (full_close(route)) strategy_entry("seed", true, missing, missing, 1);
            else if (route == Route::DeferredSell) {
                issue(false, missing, 124);
                strategy_entry("seed", true, missing, 75, 1);
            } else if (route == Route::RearmedBuy) {
                strategy_entry("seed", true, missing, missing, 1);
                strategy_exit("protect", "seed", missing, 96);
                issue(true, missing, 120);
            } else if (route == Route::Replacement) {
                strategy_entry("budget", true, 96, missing, 1);
                resting = pending("budget");
            } else if (route == Route::Limit) issue(true, 90);
            else if (route == Route::Stop) issue(true, missing, 110);
            else issue(true);
        }
        if (last_bar == 2) {
            if (full_close(route)) {
                held = physical_position().signed_units;
                if (route == Route::CloseFirst) strategy_close_all();
                issue(false);
                if (route == Route::CloseAll) strategy_close_all();
                if (route == Route::EmptyClose || route == Route::CountedClose) strategy_close("");
            } else if (route == Route::Replacement) {
                prior = pending("budget");
                issue(true, 90);
            } else if (route == Route::Limit || route == Route::Stop) {
                resting = pending("budget");
            }
        }
    }

    const Route route;
    Pending witness, at_call, resting, prior;
    bool started_flat = false, readable = true, consecutive = true;
    bool seed_counted = false, turn_counted = false;
    int calls = 0;
    double held = missing;
};

struct Scenario {
    Route route;
    const char* name;
    int fill_bar;
    double price;
    int position_steps;
};

bool check(const Scenario& s, Amount a, Budget b, bool control_ok = true) {
    Probe p(a, s.route, b);
    const bool done = p.completed(tape(s.route));
    const bool funded = b == Budget::Funded, zero = b == Budget::Zero;
    const bool replace = s.route == Route::Replacement, counted = s.route == Route::CountedClose;
    const bool sell = s.route == Route::DeferredSell, rearm = s.route == Route::RearmedBuy;
    const bool close = full_close(s.route);
    const bool turn_closes = close && s.route != Route::CloseFirst;
    const int final_pending = p.pending_order_count();
    const char* budget = funded ? "funded" : zero ? "zero" : "below lot";
    // Recorded on TradingView 2026-12-13 (order machine version 5, rule 4)
    // A written size is in units even with a zero default.
    if (!control_ok || !done || !p.consecutive || p.calls != 1 || !p.readable || !p.started_flat
        || p.witness.count != 1 || !p.witness.place || p.witness.qty != 1 || p.witness.limit != 20) {
        std::fprintf(stderr, "NOT COMPARED %s / %s / %s: funded control %d/1 complete %d/1 "
                     "error '%s'/'' consecutive %d/1 calls %d/1 readable %d/1 flat %d/1 "
                     "witness count %d/1 placed %d/1 units %g/1 limit %g/20\n",
                     s.name, name(a), budget, control_ok, done, p.last_error().c_str(),
                     p.consecutive, p.calls, p.readable, p.started_flat, p.witness.count,
                     p.witness.place != 0, p.witness.qty, p.witness.limit);
        return false;
    }
    if (replace && (p.resting.count != 1 || !p.resting.place || p.prior.count != 1
                    || p.prior.place != p.resting.place || p.prior.limit != 96 || p.prior.qty != 1)) {
        std::fprintf(stderr, "NOT COMPARED %s / %s / %s: waiting order count %d/1 placed %d/1 "
                     "prior count %d/1 same place %d/1 limit %g/96 units %g/1\n",
                     s.name, name(a), budget, p.resting.count, p.resting.place != 0,
                     p.prior.count, p.prior.place == p.resting.place, p.prior.limit, p.prior.qty);
        return false;
    }
    const auto* seed = p.only_fill("seed");
    const char* close_id = rearm ? "protect" : "Close position order";
    const auto* closed = p.only_fill(close_id);
    const int seed_bar = counted ? 1 : 2;
    const double seed_price = rearm ? 100 : 80;
    if ((close || sell || rearm) && (!seed || seed->bar != seed_bar || seed->price != seed_price
        || seed->opened != 1 || seed->closed != 0 || (close && p.held != 1))) {
        std::fprintf(stderr, "NOT COMPARED %s / %s / %s: unique seed %d/1 bar %d/%d "
                     "price %g/%g opened %g/1 closed %g/0 held before turn %g/%g\n",
                     s.name, name(a), budget, seed != nullptr, seed ? seed->bar : -1, seed_bar,
                     seed ? seed->price : missing, seed_price, seed ? seed->opened : missing,
                     seed ? seed->closed : missing, p.held, close ? 1.0 : missing);
        return false;
    }
    bool ok = true;
    if ((close && !turn_closes) || rearm) {
        ok &= closed && closed->ordinal > seed->ordinal && closed->bar == (rearm ? 2 : 3)
            && closed->price == (rearm ? 96 : 80) && closed->closed == 1 && closed->opened == 0;
    }
    if (counted) ok &= p.seed_counted && p.turn_counted && seed->at_close(ClosePoint::AfterCalculation);

    // Recorded on TradingView 2026-12-13 (order machine version 5, rule 5a)
    // The repeat call ends the old limit even if no new order can stand.
    const bool sent = funded || turn_closes;
    // Rule 18 books k steps of 0.0001 as k * 10000 whole units of 0.00000001.
    const auto units = [](int k) { return (k * 10000.0) * 1e-8; };
    const double position = funded ? units(s.position_steps) : (sell ? 1 : 0);
    const auto* fill = p.only_fill("budget");
    const std::size_t expected_fills = (close || rearm || sell ? 1U : 0U)
        + (s.route == Route::CloseFirst || rearm) + sent;
    ok &= p.at_call.count == int(sent) && (p.at_call.place != 0) == sent
        && final_pending == 0
        && p.fills.size() == expected_fills && p.live_position_size() == position;
    // Rule 18: the size is made at the call, so the view shows those units
    // while the order rests, even when the budget was not written here.
    // expectation corrected: NaN -> the resting order's units (units(steps) below).
    if (s.route == Route::Limit || s.route == Route::Stop) {
        ok &= p.resting.count == p.at_call.count && p.resting.place == p.at_call.place
            && (!sent || (p.resting.qty == p.resting.units && p.resting.units == p.at_call.units
                && (s.route == Route::Limit ? p.resting.limit == 90 : p.resting.stop == 110)));
    }
    if (replace && funded) ok &= p.at_call.place != p.prior.place && p.at_call.limit == 90;
    if (sent) {
        // A turn spends the held unit even when its own size is zero.
        const int steps = (funded ? std::abs(s.position_steps) : 0)
            + (sell || turn_closes ? 10000 : 0);
        // Compare the parts in steps: adding one to 5.6666 can round
        // differently from converting all 66666 steps at once.
        // Rule 18: the view shows the k steps made at the call, units(k).
        // expectation corrected: NaN -> units(steps).
        ok &= p.at_call.qty == units(steps) && p.at_call.units == units(steps)
            && fill && fill->incarnation == p.at_call.place
            && steps == std::round(fill->closed / 0.0001) + std::round(std::abs(fill->opened) / 0.0001)
            && fill->bar == s.fill_bar && fill->price == s.price
            && fill->opened == position && fill->closed == (sell || turn_closes ? 1 : 0)
            && (!seed || fill->ordinal > seed->ordinal) && (!closed || fill->ordinal > closed->ordinal)
            && (!turn_closes || !closed)
            && (!(counted || s.route == Route::AtClose) || fill->at_close(ClosePoint::AfterCalculation));
    } else {
        ok &= !fill;
    }
    std::printf("%s %s / %s / %s: placed %d/%d pending %d/0 fills %zu/%zu position %g/%g\n",
                ok ? "PASS" : "FAIL", s.name, name(a), budget, p.at_call.count, int(sent),
                final_pending, p.fills.size(), expected_fills, p.live_position_size(), position);
    return ok;
}
} // namespace

int main() {
    // Recorded on TradingView 2026-12-13 (order machine version 5, rule 18)
    // 800 cash = 4% of 20,000. Point value one, step 0.0001. The last
    // column is the funded position in steps, not the transaction size.
    // expectation corrected: 4 / -5 -> 8 / -10, because each unit now
    // costs the call price of 100 or 80. A resting limit uses 90 and
    // a resting stop uses 110 even across the gaps to 80 and 120.
    // expectation corrected: 4.25 / 3.5 -> 8.8888 / 7.2727, because
    // the level buys whole steps on the recorded grid.
    const Scenario cases[] = {
        {Route::Market, "market", 2, 100, 80000},
        {Route::Limit, "resting limit", 3, 80, 88888},
        {Route::Stop, "resting stop", 3, 120, 72727},
        {Route::AtClose, "bar close", 1, 100, 80000},
        {Route::CloseFirst, "close first", 3, 80, -100000},
        {Route::EmptyClose, "turn before empty close", 3, 80, -100000},
        {Route::CloseAll, "turn before close_all", 3, 80, -100000},
        {Route::CountedClose, "counted close", 2, 80, -100000},
        // expectation corrected: -2.25 / 3.25 -> -5.6666 / 6.6666, because
        // both stops are sized at 120. The sell is already reached
        // at the call and spends one unit on the seed at the open. The buy
        // reaches its level after protection has closed the seed.
        {Route::DeferredSell, "deferred sell stop", 2, 80, -56666},
        {Route::RearmedBuy, "rearmed buy stop", 2, 120, 66666},
        {Route::Replacement, "same-ID limit", 4, 90, 88888},
    };
    bool ok = true;
    for (const auto& s : cases) for (auto a : {Amount::Cash, Amount::Equity}) {
        const bool control = check(s, a, Budget::Funded);
        ok &= control;
        ok &= check(s, a, Budget::Zero, control);
        if (s.route == Route::Limit) ok &= check(s, a, Budget::BelowLot, control);
    }
    return ok ? 0 : 1;
}
