// A29 native-route twin: public quantity-intent fields preserve deferred percent.
#include "l8d_twin_support.hpp"

#include <cstdio>
#include <optional>

using namespace pineforge;
using namespace pineforge::l8d_test;

namespace {
int checks = 0, failures = 0;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; std::fprintf(stderr, "FAIL %d %s\n", __LINE__, #x); } } while (0)
struct RequestView {
    std::optional<double> intent_value;
    std::optional<double> reservation_value;
    const std::optional<double>& intent() const { return intent_value; }
    const std::optional<double>& reservation() const { return reservation_value; }
};

class Probe final : public source::L4dPineHost {
public:
    Probe() { configure_pine_strategy(fixed_config()); }
    pf_pending_order_v1_t row{}; bool copied = false;
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        strategy_exit("X", "E", missing, 95.0, missing, missing, missing, 50.0);
        const auto rows = pending_rows(this);
        if (!rows.empty()) { row = rows.front(); copied = true; }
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

// Ported from the retired test_pending_quantity_intent.cpp
// (requested_amount_is_separate_from_reserved_amount): on a held 4-unit entry
// an exit keeps its requested amount apart from the quantity it may execute.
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
    CHECK(u && u->quantity_reservation_basis_units == 4.0);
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
    CHECK(a && a->qty == 3.0 && a->requested_partial == 1U);
    CHECK(a && a->quantity_reservation_basis_units == 4.0);
}

// Ported from the retired test_pending_quantity_intent.cpp
// (minimum_slot_does_not_rewrite_fraction_intent, with the reservation facts of
// legacy_mirror_prefix_and_new_facts): 50 percent of one lot on a one-unit
// step keeps the whole lot, and a second 50 percent exit finds nothing left.
void minimum_slot_keeps_the_whole_lot() {
    const Bar bars[] = {point(100, 60'000), point(100, 120'000), point(100, 180'000)};
    HeldExitProbe b(HeldExit::HALF_LOT); b.run(bars, 3, "1", "1");
    CHECK(b.last_error().empty());
    const auto* o = find(b.first_rows, "half");
    CHECK(o != nullptr);
    CHECK(o && o->qty == 1.0 && o->requested_partial == 0U);
    CHECK(o && o->quantity_intent_kind == 3U && o->quantity_intent_denominator == 100.0);
    CHECK(o && o->quantity_reservation_present == 1U);
    CHECK(o && o->quantity_reservation_units == 1.0);
    CHECK(o && o->quantity_reservation_basis_units == 1.0);
    CHECK(b.rows.size() == 1);
    CHECK(find(b.rows, "blocked") == nullptr);
}

// Ported from the retired test_pending_quantity_intent.cpp
// (normalized_full_amount_does_not_invent_all_intent): an over-full percentage
// and a units amount equal to the position are sized to the whole position
// without becoming another kind of request.
void normalized_full_amount_keeps_its_kind() {
    const Bar bars[] = {point(100, 60'000), point(100, 120'000), point(100, 180'000)};
    HeldExitProbe fraction(HeldExit::OVER_FULL); fraction.run(bars, 3, "1", "1");
    CHECK(fraction.last_error().empty());
    const auto* f = find(fraction.rows, "X");
    CHECK(f != nullptr);
    CHECK(f && f->qty == 4.0 && f->qty_percent == 100.0 && f->requested_partial == 0U);
    CHECK(f && f->quantity_intent_kind == 3U);
    HeldExitProbe units(HeldExit::FULL_UNITS); units.run(bars, 3, "1", "1");
    CHECK(units.last_error().empty());
    const auto* u = find(units.rows, "X");
    CHECK(u != nullptr);
    CHECK(u && u->qty == 4.0);
    CHECK(u && u->quantity_intent_kind == 2U && u->quantity_intent_units == 4.0);
}
} // namespace

int main() {
    RequestView request;
    CHECK(!request.intent() && !request.reservation());
    Probe probe; const Bar bar = point(100, 60'000); probe.run(&bar, 1);
    CHECK(probe.last_error().empty());
    CHECK(probe.copied);
    CHECK(probe.row.qty_percent == 50.0);
    CHECK(probe.row.quantity_intent_kind == 3U);
    CHECK(probe.row.quantity_intent_numerator == 50.0);
    CHECK(probe.row.quantity_intent_denominator == 100.0);
    CHECK(probe.row.quantity_reservation_present == 0U);
    quantity_values_have_distinct_meaning();
    requested_amount_is_separate_from_reserved_amount();
    minimum_slot_keeps_the_whole_lot();
    normalized_full_amount_keeps_its_kind();
    return failures == 0 ? 0 : 1;
}
