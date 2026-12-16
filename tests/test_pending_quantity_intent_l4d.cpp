// A29 native-route twin: public quantity-intent fields preserve deferred percent.
#include "l8d_twin_support.hpp"

#include <cstdio>
#include <cstring>

using namespace pineforge;
using namespace pineforge::l8d_test;

namespace {
int checks = 0, failures = 0;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; std::fprintf(stderr, "FAIL %d %s\n", __LINE__, #x); } } while (0)

class Probe final : public source::L4dPineHost {
public:
    Probe() { configure_pine_strategy(fixed_config()); }
    std::vector<pf_pending_order_v1_t> rows;
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        strategy_exit("X", "E", missing, 95.0, missing, missing, missing, 50.0);
        // expectation corrected: pending X -> no X, because rule 9 requires a lot or working entry.
        // Calling X before E cannot leave a claim for the later entry.
        CHECK(pending_rows(this).empty());
        strategy_entry("E", true, 99.0, missing, 4.0);
        // Derived from rule 4 (machine play); no TradingView reading
        CHECK(strategy_pending_orders_len(this) == 1);
        strategy_exit("X", "E", missing, 95.0, missing, missing, missing, 50.0);
        rows = pending_rows(this);
    }
};

// Ported from the retired test_pending_quantity_intent.cpp
// (quantity_values_have_distinct_meaning): the real QuantityRequest keeps the
// original request and the reserved amount apart.
void quantity_values_have_distinct_meaning() {
    QuantityRequest request;
    CHECK(!request.intent() && !request.reservation());
    bool refused = false;
    try { request.reserve(1, 4); }
    catch (const std::logic_error&) { refused = true; }
    CHECK(refused && !request.reservation());
    for (double denominator : {0.0, -1.0, std::numeric_limits<double>::infinity()}) {
        bool invalid = false;
        try { (void)QuantityIntent::fraction(1, denominator); }
        catch (const std::invalid_argument&) { invalid = true; }
        CHECK(invalid);
    }
    request.request(QuantityIntent::fraction(1, 4));
    CHECK(request.is_partial(0, 0));
    request.reserve(4, 4);
    CHECK(!request.is_partial(0, 0));
    CHECK(request.intent()->numerator() == 1 && request.intent()->denominator() == 4);
    request.request(QuantityIntent::units(3));
    CHECK(!request.reservation() && !request.requests_all());
    CHECK(request.intent()->units() == 3);
    request.reserve(2, 4);
    CHECK(request.is_partial(0, 0) && request.intent()->units() == 3);
    request.request(QuantityIntent::all());
    CHECK(request.requests_all() && !request.reservation());
}

enum class HeldExit { UNITS, FRACTION, CLIPPED, HALF_LOT, OVER_FULL, FULL_UNITS };

class HeldExitProbe final : public source::L4dPineHost {
public:
    explicit HeldExitProbe(HeldExit shape) : shape_(shape) {
        configure_pine_strategy(fixed_config(100'000.0, 1.0, 10));
        if (shape_ == HeldExit::HALF_LOT) set_syminfo_metadata("qty_step", 1.0);
    }
    std::vector<pf_pending_order_v1_t> first_rows, rows;
    void on_source_bar(const Bar&) override {
        const double held = shape_ == HeldExit::HALF_LOT ? 1.0 : 4.0;
        if (pine_bar_index() == 0) strategy_entry("E", true, missing, missing, held);
        if (pine_bar_index() != 1) return;
        if (shape_ == HeldExit::UNITS)
            strategy_exit("X", "E", 120.0, 90.0, missing, missing, missing, 100.0, "", 1.0);
        if (shape_ == HeldExit::FRACTION)
            strategy_exit("X", "E", 120.0, 90.0, missing, missing, missing, 25.0);
        if (shape_ == HeldExit::CLIPPED) {
            strategy_exit("first", "E", 120.0, 90.0, missing, missing, missing, 25.0);
            strategy_exit("all", "E", 120.0, 90.0);
        }
        if (shape_ == HeldExit::HALF_LOT) {
            strategy_exit("half", "E", 120.0, 90.0, missing, missing, missing, 50.0);
            first_rows = pending_rows(this);
            strategy_exit("blocked", "E", 120.0, 90.0, missing, missing, missing, 50.0);
        }
        if (shape_ == HeldExit::OVER_FULL)
            strategy_exit("X", "E", 120.0, 90.0, missing, missing, missing, 150.0);
        if (shape_ == HeldExit::FULL_UNITS)
            strategy_exit("X", "E", 120.0, 90.0, missing, missing, missing, 50.0, "", 4.0);
        rows = pending_rows(this);
    }
private:
    HeldExit shape_;
};

void requested_amount_is_separate_from_reserved_amount() {
    const Bar bars[] = {point(100, 60'000), point(100, 120'000), point(100, 180'000)};
    HeldExitProbe units(HeldExit::UNITS); units.run(bars, 3, "1", "1");
    CHECK(units.last_error().empty());
    const auto* u = find(units.rows, "X");
    CHECK(u != nullptr);
    CHECK(u && u->qty == 1.0 && u->requested_partial == 1U);
    CHECK(u && u->quantity_intent_kind == 2U && u->quantity_intent_units == 1.0);
    // Derived from the general path (no special case); no TradingView reading; probe P-LL-grant filed
    CHECK(u && u->quantity_reservation_present == 0U);
    HeldExitProbe fraction(HeldExit::FRACTION); fraction.run(bars, 3, "1", "1");
    CHECK(fraction.last_error().empty());
    const auto* f = find(fraction.rows, "X");
    CHECK(f != nullptr);
    CHECK(f && f->qty == 1.0 && f->requested_partial == 1U);
    CHECK(f && f->quantity_intent_kind == 3U);
    CHECK(f && f->quantity_intent_numerator == 25.0);
    CHECK(f && f->quantity_intent_denominator == 100.0);
    HeldExitProbe clipped(HeldExit::CLIPPED); clipped.run(bars, 3, "1", "1");
    CHECK(clipped.last_error().empty());
    const auto* a = find(clipped.rows, "all");
    CHECK(a != nullptr);
    // Derived from rule 10; the old value had no TradingView reading
    CHECK(a && a->qty == 3.0 && a->requested_partial == 0U);
    // Derived from the general path (no special case); no TradingView reading; probe P-LL-grant filed
    CHECK(a && a->quantity_reservation_present == 0U);
}

void minimum_slot_keeps_the_whole_lot() {
    const Bar bars[] = {point(100, 60'000), point(100, 120'000), point(100, 180'000)};
    HeldExitProbe b(HeldExit::HALF_LOT); b.run(bars, 3, "1", "1");
    CHECK(b.last_error().empty());
    const auto* o = find(b.first_rows, "half");
    CHECK(o != nullptr);
    CHECK(o && o->qty == 1.0 && o->requested_partial == 0U);
    CHECK(o && o->quantity_intent_kind == 3U && o->quantity_intent_denominator == 100.0);
    // Derived from rule 10 (machine play); no TradingView reading
    CHECK(o && o->quantity_intent_numerator == 50.0);
    // Derived from the general path (no special case); no TradingView reading; probe P-LL-half-lot filed
    CHECK(o && o->quantity_reservation_present == 0U);
    CHECK(b.first_rows.size() == 2); // Derived from the general path (no special case); no TradingView reading; probe P-LL-half-lot filed
    // expectation corrected: 1 -> 2, because rule 10 grants the only step to the first bracket.
    // Its limit and stop both keep their places. The second bracket gets neither.
    CHECK(b.rows.size() == 2);
    CHECK(find(b.rows, "half") != nullptr);
    CHECK(find(b.rows, "blocked") == nullptr);
}

void normalized_full_amount_keeps_its_kind() {
    const Bar bars[] = {point(100, 60'000), point(100, 120'000), point(100, 180'000)};
    HeldExitProbe fraction(HeldExit::OVER_FULL); fraction.run(bars, 3, "1", "1");
    CHECK(fraction.last_error().empty());
    const auto* f = find(fraction.rows, "X");
    CHECK(f != nullptr);
    // Derived from rule 10; the old value had no TradingView reading
    CHECK(f && f->qty == 4.0 && f->qty_percent == 150.0 && f->requested_partial == 0U);
    // Derived from rule 10 (machine play); no TradingView reading
    CHECK(f && f->quantity_intent_kind == 3U && f->quantity_intent_numerator == 150.0);
    HeldExitProbe units(HeldExit::FULL_UNITS); units.run(bars, 3, "1", "1");
    CHECK(units.last_error().empty());
    const auto* u = find(units.rows, "X");
    CHECK(u != nullptr);
    CHECK(u && u->qty == 4.0);
    CHECK(u && u->quantity_intent_kind == 2U && u->quantity_intent_units == 4.0);
}
} // namespace

int main() {
    Probe probe; const Bar bar = point(100, 60'000); probe.run(&bar, 1);
    CHECK(probe.last_error().empty());
    const auto* x = find(probe.rows, "X");
    // Derived from the general path (no special case); no TradingView reading; probe P-LL-waiting-X filed
    CHECK(probe.rows.size() == 2 && find(probe.rows, "E"));
    // Derived from the general path (no special case); no TradingView reading; probe P-LL-waiting-X filed
    CHECK(x && std::strcmp(x->from_entry, "E") == 0 && std::isnan(x->qty));
    // Derived from rule 10 (machine play); no TradingView reading
    CHECK(x && x->stop_price == 95.0 && x->requested_partial == 1U);
    CHECK(x && x->qty_percent == 50.0);
    CHECK(x && x->quantity_intent_kind == 3U);
    CHECK(x && x->quantity_intent_numerator == 50.0);
    CHECK(x && x->quantity_intent_denominator == 100.0);
    CHECK(x && x->quantity_reservation_present == 0U);
    quantity_values_have_distinct_meaning();
    requested_amount_is_separate_from_reserved_amount();
    minimum_slot_keeps_the_whole_lot();
    normalized_full_amount_keeps_its_kind();
    return failures == 0 ? 0 : 1;
}
