// A29 native-route twin: public quantity-intent fields preserve deferred percent.
#include "l8d_twin_support.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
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

// Older readers stop at the first field appended after their layout.
void pending_prefixes(Probe& probe) {
    using Row = pf_pending_order_v1_t;
    struct Boundary { int index; const char* name; std::size_t bytes; };
    const Boundary boundaries[] = {
        {108, "replaced_order_incarnation", offsetof(Row, replaced_order_incarnation)},
        {109, "birth_timestamp", offsetof(Row, birth_timestamp)},
        {121, "quantity_intent_kind", offsetof(Row, quantity_intent_kind)},
        {142, "reservation_expansion_position_cycle", offsetof(Row, reservation_expansion_position_cycle)},
        {149, "pine_frozen_market_instruction_kind", offsetof(Row, pine_frozen_market_instruction_kind)},
        {318, "market_admission_observation_present", offsetof(Row, market_admission_observation_present)},
    };
    int count = 0;
    const auto* layout = strategy_pending_order_layout(&count);
    CHECK(layout && count == PF_PENDING_ORDER_FIELD_COUNT);
    if (!layout || count <= 318) return;
    Row full{};
    CHECK(strategy_pending_order_get(&probe, 1, &full, sizeof(full)) == 0);
    CHECK(std::strcmp(full.id, "X") == 0);
    for (const auto& end : boundaries) {
        CHECK(std::strcmp(layout[end.index].name, end.name) == 0);
        CHECK(layout[end.index].offset == end.bytes);
        std::vector<unsigned char> bytes(sizeof(full), 0xa5);
        CHECK(strategy_pending_order_get(&probe, 1, bytes.data(), end.bytes) == 0);
        CHECK(std::memcmp(bytes.data(), &full, end.bytes) == 0);
        CHECK(std::all_of(bytes.begin() + end.bytes, bytes.end(),
                          [](unsigned char byte) { return byte == 0xa5; }));
    }
}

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
    // Equal grants do not make one unit and a quarter of each lot the same request.
    CHECK(units.broker_state_hash() != fraction.broker_state_hash());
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
    // Rule 10: the one-step minimum fills the lot without turning half into a request for all.
    CHECK(o && !o->full_percent_exit_request);
    CHECK(o && o->quantity_intent_kind == 3U && o->quantity_intent_denominator == 100.0);
    // Derived from rule 10 (machine play); no TradingView reading
    CHECK(o && o->quantity_intent_numerator == 50.0);
    // Derived from the general path (no special case); no TradingView reading; probe P-LL-half-lot filed
    CHECK(o && o->quantity_reservation_present == 0U);
    // expectation corrected: 2 -> 1, because the host shows both prices of the first bracket together.
    CHECK(b.first_rows.size() == 1);
    CHECK(o && o->limit_price == 120.0 && o->stop_price == 90.0);
    // expectation corrected: 2 -> 1, because the second bracket gets no step and adds no row.
    CHECK(b.rows.size() == 1);
    CHECK(find(b.rows, "half") != nullptr);
    CHECK(find(b.rows, "blocked") == nullptr);
}

void normalized_full_amount_keeps_its_kind() {
    const Bar bars[] = {point(100, 60'000), point(100, 120'000), point(100, 180'000)};
    HeldExitProbe fraction(HeldExit::OVER_FULL); fraction.run(bars, 3, "1", "1");
    // expectation corrected: an exit of the whole lot -> a stop, because a share above 100
    // percent is recorded on TradingView now: it stops the run with RE10025.
    CHECK(fraction.last_error().find("It must not be above 100.") != std::string::npos);
    CHECK(find(fraction.rows, "X") == nullptr);
    HeldExitProbe units(HeldExit::FULL_UNITS); units.run(bars, 3, "1", "1");
    CHECK(units.last_error().empty());
    const auto* u = find(units.rows, "X");
    CHECK(u != nullptr);
    CHECK(u && u->qty == 4.0);
    CHECK(u && u->quantity_intent_kind == 2U && u->quantity_intent_units == 4.0);
}

class WaitingExits final : public source::L4dPineHost {
public:
    WaitingExits() { configure_pine_strategy(fixed_config()); }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            strategy_entry("E", true, missing, missing, 4);
            strategy_exit("quarter", "E", 120, 90, missing, missing, missing, 25);
            strategy_exit("rest", "E", 125, 85);
            const auto waiting = pending_rows(this);
            const auto* part = find(waiting, "quarter");
            const auto* rest = find(waiting, "rest");
            CHECK(part && std::isnan(part->qty) && part->requested_partial);
            CHECK(rest && std::isnan(rest->qty) && rest->quantity_intent_kind == 1);
            // Rules 9 and 10: before the lot opens, a whole-lot call has no partial claim.
            CHECK(rest && !rest->requested_partial);
        }
        if (pine_bar_index() == 1) {
            const auto bound = pending_rows(this);
            const auto* part = find(bound, "quarter");
            const auto* rest = find(bound, "rest");
            CHECK(live_position_size() == 4 && bound.size() == 2);
            CHECK(part && part->qty == 1 && part->quantity_intent_numerator == 25);
            // Rule 10: one step out of four is still a partial exit after binding.
            CHECK(part && part->requested_partial);
            CHECK(rest && rest->qty == 3 && rest->quantity_intent_kind == 1);
            CHECK(rest && rest->full_percent_exit_request && !rest->requested_partial);
            strategy_cancel("rest");
            CHECK(pending_order_count() == 1);
        }
        if (pine_bar_index() != 2) return;
        CHECK(live_position_size() == 3 && pending_order_count() == 0);
        // A spent id cannot claim this lot again, even for the whole remainder.
        strategy_exit("quarter", "E", 120, 90, missing, missing, missing, 25);
        CHECK(pending_order_count() == 0);
        strategy_exit("quarter", "E", 120, 90);
        CHECK(pending_order_count() == 0);
        strategy_exit("fresh", "E", 120, 90);
        const auto rows = pending_rows(this);
        const auto* fresh = find(rows, "fresh");
        CHECK(fresh && fresh->qty == 3 && fresh->quantity_intent_kind == 1);
    }
};

class GroupCut final : public source::L4dPineHost {
public:
    GroupCut() { configure_pine_strategy(fixed_config()); }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("E", true, missing, missing, 4);
        if (pine_bar_index() == 1) {
            strategy_exit("X", "E", 120, missing, missing, missing, missing, 25);
            const auto before = pending_rows(this);
            strategy_exit("X", "E", 120, missing, missing, missing, missing, missing, "", missing, "Q");
            const auto after = pending_rows(this);
            CHECK(before.size() == 1 && before.front().qty == 1 && before.front().requested_partial);
            CHECK(after.size() == 1 && after.front().qty == 4 && !after.front().requested_partial);
            strategy_order("trim", false, 1, 110, missing, "Q", 2);
        }
        if (pine_bar_index() != 2) return;
        // A sibling sell takes one unit off the working price, not the request.
        const auto rows = pending_rows(this);
        const auto* held = find(rows, "X");
        CHECK(rows.size() == 1 && held && held->qty == 3);
        CHECK(held && !held->requested_partial && held->quantity_intent_kind == 1);
        CHECK(live_position_size() == 3);
    }
};

class FiniteCut final : public source::L4dPineHost {
public:
    FiniteCut() { configure_pine_strategy(fixed_config()); }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("E", true, missing, missing, 10);
        if (pine_bar_index() != 1) return;
        strategy_exit("X", "E", 120, missing, missing, missing, missing, missing, "", 4, "G");
        strategy_order("trim", false, 2, 105, missing, "G", 2);
        strategy_order("cut", false, 6, 110);
    }
};

void finite_request_after_cuts() {
    const Bar bars[] = {point(100, 60'000), point(100, 120'000), {100,110,100,110,1,180'000}};
    FiniteCut host;
    host.run(bars, 3, "1", "1");
    CHECK(host.last_error().empty() && host.live_position_size() == 2);
    const auto rows = pending_rows(&host);
    const auto* x = find(rows, "X");
    // Rules 10 and 14: the group leaves two, then the lot falls to two. Four of ten stays partial.
    CHECK(rows.size() == 1 && x && x->qty == 2 && x->quantity_intent_units == 4 && x->requested_partial);
}

class AlmostAll final : public source::L4dPineHost {
public:
    AlmostAll(double percent, double units) : percent_(percent), units_(units) {
        configure_pine_strategy(fixed_config(100'000.0, 1.0, 2));
        set_syminfo_metadata("qty_step", 1.0);
    }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("seed", true, missing, missing, 10);
        if (pine_bar_index() != 1) return;
        strategy_entry("add", true, missing, missing, 2);
        strategy_exit("X", "", 120, missing, missing, missing, missing, percent_);
        const auto before = pending_rows(this);
        strategy_exit("X", "", 120, missing);
        const auto after = pending_rows(this);
        const auto* share = find(before, "X");
        const auto* whole = find(after, "X");
        // The new whole-lot plan takes all ten.
        CHECK(share && share->qty == units_ && share->quantity_intent_kind == 3
              && share->quantity_intent_numerator == percent_ && share->requested_partial == (units_ < 10)
              && whole && whole->qty == 10 && whole->quantity_intent_kind == 1);
    }
private:
    double percent_, units_;
};

void almost_the_whole_lot() {
    const Bar bars[] = {point(100, 60'000), point(100, 120'000)};
    const struct { double percent, units; } rows[] = {
        {99.9, 9}, // 9.99 steps
        // 9.99999999995 steps. A share ends at a whole step if it lies a millionth of a step or
        // less under it. expectation corrected: 9 -> 10, because shares are counted like that now
        // (docs/order-machine.md, "Count a share from the lot's original units").
        {100 - std::ldexp(1.0, -31), 10},
    };
    for (const auto& row : rows) {
        AlmostAll almost(row.percent, row.units);
        almost.run(bars, 2, "1", "1");
        CHECK(almost.last_error().empty() && almost.pending_order_count() == 2);
    }
}
} // namespace

int main() {
    Probe probe; const Bar bar = point(100, 60'000); probe.run(&bar, 1);
    CHECK(probe.last_error().empty());
    const auto* x = find(probe.rows, "X");
    // Derived from the general path (no special case); no TradingView reading; probe P-LL-waiting-X filed
    CHECK(probe.rows.size() == 2 && find(probe.rows, "E"));
    // Rules 4 and 10: the entry has its own four units and no exit plan.
    const auto* entry = find(probe.rows, "E");
    CHECK(entry && entry->qty == 4 && !entry->quantity_intent_kind
          && !entry->quantity_reservation_present && !entry->requested_partial
          && !entry->full_percent_exit_request);
    // Derived from the general path (no special case); no TradingView reading; probe P-LL-waiting-X filed
    CHECK(x && std::strcmp(x->from_entry, "E") == 0 && std::isnan(x->qty));
    // Derived from rule 10 (machine play); no TradingView reading
    CHECK(x && x->stop_price == 95.0 && x->requested_partial == 1U);
    CHECK(x && x->qty_percent == 50.0);
    CHECK(x && x->quantity_intent_kind == 3U);
    CHECK(x && x->quantity_intent_numerator == 50.0);
    CHECK(x && x->quantity_intent_denominator == 100.0);
    CHECK(x && x->quantity_reservation_present == 0U);
    pending_prefixes(probe);
    quantity_values_have_distinct_meaning();
    requested_amount_is_separate_from_reserved_amount();
    minimum_slot_keeps_the_whole_lot();
    normalized_full_amount_keeps_its_kind();
    const Bar bars[] = {point(100, 60'000), point(100, 120'000), point(90, 180'000)};
    WaitingExits waiting;
    waiting.run(bars, 3, "1", "1");
    CHECK(waiting.last_error().empty() && waiting.trade_count() == 1);
    CHECK(waiting.pending_order_count() == 1);
    const Bar cut[] = {bars[0], bars[1], point(110, 180'000)};
    GroupCut reduced;
    reduced.run(cut, 3, "1", "1");
    CHECK(reduced.last_error().empty() && reduced.trade_count() == 1);
    reduced.run(cut, 1, "1", "1");
    const auto reset = pending_rows(&reduced);
    CHECK(reduced.last_error().empty() && reset.size() == 1 && find(reset, "E"));
    finite_request_after_cuts();
    almost_the_whole_lot();
    return failures == 0 ? 0 : 1;
}
