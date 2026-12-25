// L7 pure-native witnesses for order ergonomics: the working-request
// snapshot, bulk cancellation, owner-fill anchored levels, tick-spelled
// trailing offsets, retained trigger state on replace, and the toolkit
// bracket against the same legs submitted by hand. No generated source host
// or adapter participates.
#include <pineforge/native_toolkit.hpp>

#include "native_current_fixture.hpp"

#include <optional>
#include <string>
#include <vector>

using namespace r4_test;
namespace tk = pineforge::native_toolkit;

namespace {

// One flat bar per price, exactly like the fixture's run helper, but kept
// local so a scenario can assert on the bar timestamps it drove.
std::vector<Bar> flat_bars(std::initializer_list<double> prices) {
    std::vector<Bar> bars;
    for (double price : prices) {
        bars.push_back({price, price, price, price, 1.0, T + int64_t(bars.size()) * 60000});
    }
    return bars;
}

double units_of(const no::RemainingProjection& remaining) {
    if (const auto* units = std::get_if<no::RemainingProjectionUnits>(&remaining)) return units->q;
    return -1.0;
}

const no::ExecutionAppliedEvent* applied_for(const std::vector<no::ExecutionAppliedEvent>& rows,
                                             const no::RequestHandle& handle) {
    for (const auto& row : rows) {
        if (row.definition && row.definition->handle == handle) return &row;
    }
    return nullptr;
}

// 1. The snapshot is exactly the live book, before and after a fill.
void working_snapshot_tracks_the_live_book() {
    struct SnapshotHost final : Host {
        no::RequestHandle entry, resting;
        std::vector<NativeWorkingRequest> at_open, after_fill;
        std::optional<no::RemainingProjection> last_applied, applied_when_snapshotted;
        double units_when_snapshotted = 0.0;
        int opens = 0;

        void on_native_bar_open(const Bar&, const NativeDecisionContext&) override {
            if (++opens == 1) {
                at_open = native_working_requests();
            } else if (opens == 2) {
                after_fill = native_working_requests();
                applied_when_snapshotted = last_applied;
                units_when_snapshotted = physical_position().signed_units;
            }
        }
        void on_native_applied(const no::ExecutionAppliedEvent& event,
                               const NativeDecisionContext& context) override {
            if (event.definition && event.definition->handle == entry) {
                last_applied = event.remaining_after;
            }
            Host::on_native_applied(event, context);
        }
    };

    SnapshotHost host;
    host.beginning = [&](Host& base) {
        auto entry = tx(3.0, "entry");
        host.entry = put(base, entry);
        auto resting = tx(1.0, "resting");
        resting.trigger = no::Limit{50.0};
        host.resting = put(base, resting);
    };

    REQUIRE(host.configure_native(spec("l7-working")).status == NativeSetupStatus::Applied);
    const auto bars = flat_bars({100.0, 100.0});
    host.run(bars.data(), int(bars.size()));

    // Nothing has matched yet at the first open: both requests are working
    // for their whole submitted quantity.
    REQUIRE(host.at_open.size() == 2);
    CHECK(host.at_open[0].definition->handle == host.entry);
    CHECK(host.at_open[1].definition->handle == host.resting);
    near(units_of(host.at_open[0].remaining), 3.0);
    near(units_of(host.at_open[1].remaining), 1.0);
    CHECK(std::holds_alternative<no::MarketReady>(host.at_open[0].trigger_state));
    CHECK(std::holds_alternative<no::LimitReady>(host.at_open[1].trigger_state));

    // rules :152: a collected market order trades its entire working size.
    // expectation corrected: positive remainder -> 0, two live rows -> one,
    // because the three units trade together, irrespective of bar volume.
    REQUIRE(host.applied_when_snapshotted.has_value());
    const double working = units_of(*host.applied_when_snapshotted);
    CHECK(working == 0.0);
    REQUIRE(host.after_fill.size() == 1);
    CHECK(host.after_fill[0].definition->handle != host.entry);
    CHECK(host.after_fill[0].definition->handle == host.resting);
    near(units_of(host.after_fill[0].remaining), 1.0);
    CHECK(std::holds_alternative<no::LimitReady>(host.after_fill[0].trigger_state));
    near(host.units_when_snapshotted, 3.0 - working);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 1);
    CHECK(fills.front().handle() == host.entry);
    CHECK(fills.front().filled_working == 3.0);
    CHECK(fills.front().terminal);
    CHECK(fills.front().terminal_reason == no::AppliedTerminalReason::WorkingUnitsSatisfied);
    near(units_of(fills.front().remaining_after), working);

    // A terminal request leaves the snapshot.
    CHECK(host.physical_position().signed_units == 3.0);
    const auto remaining_rows = host.native_working_requests();
    REQUIRE(remaining_rows.size() == 1);
    CHECK(remaining_rows[0].definition->handle == host.resting);
    completed(host);
}

// 2. cancel_where cancels exactly the matching comments; cancel_all empties
//    the book and emits one CancelledEvent per request.
void bulk_cancellation_is_exact() {
    Host host;
    no::RequestHandle keep_a, keep_b, drop;
    std::size_t where_count = 0, all_count = 0, live_after_where = 0, live_after_all = 0;
    std::size_t cancelled_after_where = 0;
    bool ran = false;
    host.beginning = [&](Host& base) {
        auto make = [&](const char* label, const char* comment) {
            no::Request request{no::Transact{1.0}, label, comment};
            request.trigger = no::Limit{50.0};
            return put(base, request);
        };
        keep_a = make("a", "keep");
        drop = make("b", "drop");
        keep_b = make("c", "keep");
    };
    host.calculation = [&](Host& base) {
        if (ran) return;
        ran = true;
        where_count = base.cancel_where("drop");
        live_after_where = base.native_working_requests().size();
        cancelled_after_where = events<no::CancelledEvent>(base).size();
        all_count = base.cancel_all();
        live_after_all = base.native_working_requests().size();
    };

    run(host, spec("l7-cancel"), {100.0, 100.0});

    CHECK(where_count == 1);
    CHECK(live_after_where == 2);
    CHECK(cancelled_after_where == 1);
    CHECK(all_count == 2);
    CHECK(live_after_all == 0);
    const auto cancelled = events<no::CancelledEvent>(host);
    REQUIRE(cancelled.size() == 3);
    CHECK(cancelled[0].handle() == drop);
    CHECK(cancelled[0].request().comment == "drop");
    CHECK(cancelled[1].handle() == keep_a);
    CHECK(cancelled[2].handle() == keep_b);
    for (const auto& row : cancelled) CHECK(row.reason == no::CancelReason::User);
    CHECK(host.cancel_all() == 0);
    completed(host);
}

// 2b. The field selector picks WHICH identity text cancel_where compares:
//     NativeRequestField::Label addresses the requests a host issued under
//     its own id, and the comment form keeps matching comments only. The
//     probe crosses the two fields on purpose — the label of one request is
//     the comment of another — so a form that read the wrong field would
//     cancel the wrong rows rather than none.
void label_cancellation_is_exact() {
    Host host;
    no::RequestHandle leg_a, leg_b, other;
    std::size_t label_count = 0, live_after_label = 0, comment_count = 0;
    std::size_t live_after_comment = 0, unknown_count = 0, comment_hits_label = 0;
    bool ran = false;
    host.beginning = [&](Host& base) {
        auto make = [&](const char* label, const char* comment) {
            no::Request request{no::Transact{1.0}, label, comment};
            request.trigger = no::Limit{50.0};
            return put(base, request);
        };
        leg_a = make("leg", "entry");
        leg_b = make("leg", "exit");
        other = make("other", "leg");
    };
    host.calculation = [&](Host& base) {
        if (ran) return;
        ran = true;
        // The comment form never reads a label: "leg" is two labels here and
        // exactly one comment.
        comment_hits_label = base.cancel_where("leg");
        label_count = base.cancel_where("leg", NativeRequestField::Label);
        live_after_label = base.native_working_requests().size();
        comment_count = base.cancel_where("leg", NativeRequestField::Comment);
        live_after_comment = base.native_working_requests().size();
        unknown_count = base.cancel_where("leg", NativeRequestField::Label);
    };

    run(host, spec("l7-cancel-label"), {100.0, 100.0});

    // The comment form cancelled the one request whose COMMENT is "leg".
    CHECK(comment_hits_label == 1);
    // The label form then cancelled exactly the two labelled requests.
    CHECK(label_count == 2);
    CHECK(live_after_label == 0);
    // Nothing is left for either form once the book is empty, and an
    // unmatched text is not a command.
    CHECK(comment_count == 0);
    CHECK(live_after_comment == 0);
    CHECK(unknown_count == 0);

    const auto cancelled = events<no::CancelledEvent>(host);
    REQUIRE(cancelled.size() == 3);
    CHECK(cancelled[0].handle() == other);
    CHECK(cancelled[0].request().label == "other");
    CHECK(cancelled[0].request().comment == "leg");
    CHECK(cancelled[1].handle() == leg_a);
    CHECK(cancelled[1].request().label == "leg");
    CHECK(cancelled[2].handle() == leg_b);
    CHECK(cancelled[2].request().label == "leg");
    for (const auto& row : cancelled) CHECK(row.reason == no::CancelReason::User);
    completed(host);
}

// 3. A tick-spelled anchor becomes fill + offset * tick at the arm.
void anchored_stop_arms_at_the_owner_fill() {
    Host host;
    no::RequestHandle parent, leg;
    host.beginning = [&](Host& base) {
        parent = put(base, tx(1.0, "parent"));
        no::Request stop{no::Reduce{no::OwnerOpenedUnits{}}, "stop", ""};
        stop.owner = no::WaitForApplied{parent};
        stop.trigger = no::Stop{0.0};
        stop.anchor = no::FromOwnerFill{-10.0, true};
        leg = put(base, stop);
    };

    run(host, spec("l7-anchor"), {100.0, 99.8});

    const auto armed = events<no::ArmedEvent>(host);
    REQUIRE(armed.size() == 1);
    REQUIRE(armed[0].definition && armed[0].definition->handle == leg);
    const auto* level = std::get_if<no::Stop>(&armed[0].definition->request.trigger);
    REQUIRE(level != nullptr);
    near(level->price, 99.9);
    // The materialized definition reads as the absolute level it now is.
    CHECK(std::holds_alternative<no::Absolute>(armed[0].definition->request.anchor));

    const auto applied = events<no::ExecutionAppliedEvent>(host);
    const auto* entry = applied_for(applied, parent);
    const auto* exit = applied_for(applied, leg);
    REQUIRE(entry != nullptr && exit != nullptr);
    near(entry->resolved_price, 100.0);
    near(exit->resolved_price, 99.8);
    near(exit->closed_units, 1.0);
    CHECK(host.physical_position().signed_units == 0.0);
    completed(host);
}

// A resting trail exit over one entry, used by the trailing scenarios.
struct TrailHost final : Host {
    no::Trail trail{};
    no::RequestHandle entry, exit;
    void arm(double units = 1.0) {
        beginning = [this, units](Host& base) {
            entry = put(base, tx(units, "entry"));
            no::Request request{no::Reduce{no::ExplicitUnits{1.0}}, "trail", ""};
            request.trigger = trail;
            exit = put(base, request);
        };
    }
};

// 4. A tick-spelled offset is the price-spelled offset, bar for bar.
void tick_offset_matches_the_price_offset() {
    const auto bars = flat_bars({100.0, 101.0, 102.0, 101.9});

    TrailHost priced;
    priced.trail = no::Trail{0.02, 100.5};
    priced.arm();
    REQUIRE(priced.configure_native(spec("l7-trail-ticks")).status == NativeSetupStatus::Applied);
    priced.run(bars.data(), int(bars.size()));

    TrailHost ticked;
    ticked.trail = no::Trail{0.0, 100.5, no::TrailTicks{2.0}};
    ticked.arm();
    REQUIRE(ticked.configure_native(spec("l7-trail-ticks")).status == NativeSetupStatus::Applied);
    ticked.run(bars.data(), int(bars.size()));

    // The spelling is resolved at acceptance, so the accepted request is the
    // price-spelled one and nothing downstream can tell the two runs apart.
    const auto accepted = events<no::AcceptedEvent>(ticked);
    REQUIRE(accepted.size() == 2);
    const auto* resolved = std::get_if<no::Trail>(&accepted[1].request().trigger);
    REQUIRE(resolved != nullptr);
    CHECK(!resolved->ticks.has_value());
    CHECK(resolved->offset == 0.02);

    const auto priced_applied = events<no::ExecutionAppliedEvent>(priced);
    const auto ticked_applied = events<no::ExecutionAppliedEvent>(ticked);
    REQUIRE(priced_applied.size() == 2);
    REQUIRE(ticked_applied.size() == priced_applied.size());
    for (std::size_t i = 0; i < priced_applied.size(); ++i) {
        CHECK(priced_applied[i].ordinal == ticked_applied[i].ordinal);
        CHECK(priced_applied[i].resolved_price == ticked_applied[i].resolved_price);
        CHECK(priced_applied[i].closed_units == ticked_applied[i].closed_units);
        CHECK(priced_applied[i].opened_units == ticked_applied[i].opened_units);
    }
    near(priced_applied[1].resolved_price, 101.9);
    CHECK(priced.native_continuation_hash() == ticked.native_continuation_hash());
    completed(priced);
    completed(ticked);
}

// The entry bar is flat, two ticks short of the 100 arm on either side.
// The tick is 1, so both spellings name the same distance.
void check_trail_print(double units, double ticks, double open, double high, double low,
                       double price, NativePathPhase phase, double t) {
    for (const auto& trail : {no::Trail{0.0, 100.0, no::TrailTicks{ticks}}, no::Trail{ticks, 100.0}}) {
        TrailHost host;
        host.trail = trail;
        host.arm(units);
        auto setup = spec("trail-print");
        setup.price_tick = 1.0;
        REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
        auto bars = flat_bars({100 - 2 * units, open});
        bars.back().high = high;
        bars.back().low = low;
        host.run(bars.data(), int(bars.size()));
        completed(host);

        const auto applied = events<no::ExecutionAppliedEvent>(host);
        REQUIRE(applied.size() == 2);
        const auto* exit = applied_for(applied, host.exit);
        REQUIRE(exit != nullptr);
        CHECK(exit->resolved_price == price);
        CHECK(exit->cursor.point.interval_index == 1);
        CHECK(exit->cursor.point.path_phase == phase);
        CHECK(exit->cursor.t == t);
        CHECK(host.physical_position().signed_units == 0.0);
    }
}

void part_of_a_tick_counts() {
    // A tick and a half from 100 is 98.5 and 101.5, and the stops work there, halfway
    // down to 97 or up to 103.
    // expectation corrected: 98 -> 98.5, 102 -> 101.5, 99 -> 99.5 and 101 -> 100.5,
    // because NativePriceGrid::None "rounds nothing" (native_run_spec.hpp).
    check_trail_print(1, 1.5, 100, 100, 97, 98.5, NativePathPhase::Low, 0.5);
    check_trail_print(-1, 1.5, 100, 103, 100, 101.5, NativePathPhase::High, 0.5);
    // Half a tick is a distance too: the stops work at 99.5 and 100.5.
    check_trail_print(1, 0.5, 100, 100, 99, 99.5, NativePathPhase::Low, 0.5);
    check_trail_print(-1, 0.5, 100, 101, 100, 100.5, NativePathPhase::High, 0.5);
}

// Three ticks, computed as a price over a tick, lie one bit below three. They
// stay three: the stop stands 0.3 behind the best and not 0.2.
void computed_count_keeps_its_last_tick() {
    const double three = 0.3 / 0.1;
    CHECK(three < 3.0);
    for (const double side : {1.0, -1.0}) {
        TrailHost host;
        host.trail.ticks = no::TrailTicks{three};
        host.arm(side);
        auto setup = spec("computed-count");
        setup.price_tick = 0.1;
        run(host, setup, {100.0, 100 + side * 2.0, 100 + side * 1.8, 100 + side * 1.6});
        completed(host);

        const auto applied = events<no::ExecutionAppliedEvent>(host);
        REQUIRE(applied.size() == 2);
        const auto* exit = applied_for(applied, host.exit);
        REQUIRE(exit != nullptr);
        CHECK(exit->cursor.point.interval_index == 3);
        near(exit->resolved_price, 100 + side * 1.6);
        CHECK(host.physical_position().signed_units == 0.0);
    }
}

void one_tick_offset_waits_for_the_stop() {
    // One tick from 100 is 99 for the sell and 101 for the buy, halfway
    // down to 98 or up to 102. Neither stop is reached at the open.
    check_trail_print(1, 1, 100, 100, 98, 99, NativePathPhase::Low, 0.5);
    check_trail_print(-1, 1, 100, 102, 100, 101, NativePathPhase::High, 0.5);
}

no::Request close_behind(const no::Trail& trail) {
    no::Request request{no::Reduce{no::ExplicitUnits{1.0}}, "trail", ""};
    request.trigger = trail;
    return request;
}

// The prices below are those of a long lot. A short one has them mirrored at 100.
double seen_from(double side, double price) { return side > 0 ? price : 200 - price; }

struct Path { double open, high, low, close; };

std::vector<Bar> path_bars(double side, std::initializer_list<Path> path) {
    std::vector<Bar> bars;
    for (const auto& bar : path) {
        const double high = seen_from(side, side > 0 ? bar.high : bar.low);
        const double low = seen_from(side, side > 0 ? bar.low : bar.high);
        bars.push_back({seen_from(side, bar.open), high, low, seen_from(side, bar.close), 1.0,
                        T + int64_t(bars.size()) * 60000});
    }
    return bars;
}

constexpr Path kFlat{100, 100, 100, 100};

void check_ride_end(const Host& host, const no::RequestHandle& trail, double price, int bar) {
    completed(host);
    const auto applied = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(applied.size() == 2);
    const auto* exit = applied_for(applied, trail);
    REQUIRE(exit != nullptr);
    CHECK(exit->resolved_price == price);
    CHECK(exit->cursor.point.interval_index == bar);
    CHECK(host.physical_position().signed_units == 0.0);
}

// 5. A trail with a distance of zero rides the best price. "A price at the best price leaves
// it alone; the first price beyond it ends the ride, at the best price"
// (docs/pages/native-engine.md).
void check_ride(double side, std::initializer_list<Path> path, double price, int bar) {
    constexpr auto none = NativePriceGrid::None, on_tick = NativePriceGrid::QuantizeFillsAndTriggers;
    struct Row { NativePriceGrid grid; no::Trail trail; };
    for (const auto& row : {
             Row{none, no::Trail{0.0}}, Row{none, no::Trail{0.0, std::nullopt, no::TrailTicks{0.0}}},
             Row{on_tick, no::Trail{0.0}},
             // Too small to move the stop.
             Row{none, no::Trail{1e-20}}, Row{on_tick, no::Trail{1e-9}},
             // On the way from 102.50 the fill starts at 102.496, and the nearest 0.01 is 102.50.
             Row{on_tick, no::Trail{0.004}}}) {
        TrailHost host;
        host.trail = row.trail;
        host.arm(side);
        auto setup = spec("trail-zero");
        setup.price_grid = row.grid;
        REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
        const auto bars = path_bars(side, path);
        host.run(bars.data(), int(bars.size()));
        check_ride_end(host, host.exit, seen_from(side, price), bar);
    }
}

void a_trail_with_a_distance_of_zero_rides_the_best_price() {
    for (const double side : {1.0, -1.0}) {
        // Nothing trades while the bars stay at the best of 100. The fourth bar makes 102.50 its
        // best, and on the way from there to the close of 101 the trail sells at 102.50.
        check_ride(side, {kFlat, kFlat, kFlat, {100, 102.5, 100, 101}, {101, 101, 100, 100}, kFlat},
                   102.5, 3);
        // The same with a best of 102.80.
        check_ride(side, {kFlat, kFlat, kFlat, {100, 102.8, 100, 101}, {101, 101, 100, 100}, kFlat},
                   102.8, 3);
        // The fourth bar ends at its best and the fifth opens there. Only the way down to 101
        // goes beyond it.
        check_ride(side, {kFlat, kFlat, kFlat, {100, 102.5, 100, 102.5}, {102.5, 102.5, 101, 101}},
                   102.5, 4);
        // Behind a gap the stop trades at the opening's price of 101.50, like every stop.
        check_ride(side, {kFlat, kFlat, kFlat, {100, 102.5, 100, 102.5}, {101.5, 102, 101, 101}},
                   101.5, 4);
    }
}

// A child starts at the price at which its entry trades, here on the way of the second bar.
void a_child_with_a_distance_of_zero_rides_from_its_entry() {
    struct Row { no::Trigger entry; Path bar; double price, t; };
    for (const double side : {1.0, -1.0}) {
        for (const auto& row : {
                 // In at 101. The way goes on up to 103, and from there to the close of 102.
                 Row{no::Stop{seen_from(side, 101)}, {100, 103, 100, 102}, 103, 0},
                 // In at 99, halfway down to 98. The very next price lies beyond the best of 99.
                 Row{no::Limit{seen_from(side, 99)}, {100, 100, 98, 98}, 99, 0.5}}) {
            Host host;
            no::RequestHandle child;
            host.beginning = [&](Host& base) {
                auto entry = tx(side, "entry");
                entry.trigger = row.entry;
                no::Request trail{no::Reduce{no::OwnerOpenedUnits{}}, "trail", ""};
                trail.owner = no::WaitForApplied{put(base, entry)};
                trail.trigger = no::Trail{0.0};
                child = put(base, trail);
            };
            REQUIRE(host.configure_native(spec("trail-zero-child")).status == NativeSetupStatus::Applied);
            const auto bars = path_bars(side, {kFlat, row.bar});
            host.run(bars.data(), int(bars.size()));
            completed(host);

            const auto applied = events<no::ExecutionAppliedEvent>(host);
            REQUIRE(applied.size() == 2);
            const auto* exit = applied_for(applied, child);
            REQUIRE(exit != nullptr);
            CHECK(exit->resolved_price == seen_from(side, row.price));
            CHECK(exit->cursor.point.interval_index == 1);
            CHECK(exit->cursor.t == row.t);
            CHECK(host.physical_position().signed_units == 0.0);
        }
    }
}

// The program sends the next trail in the notice of each fill. It counts from the price there,
// and the way goes on beyond it, so each one trades there at once: the first behind the entry,
// and the second and the third behind the trail before them.
void a_trail_sent_in_the_notice_of_another_leaves_the_same_price() {
    for (const double side : {1.0, -1.0}) {
        Host host;
        std::vector<no::RequestHandle> trails;
        host.beginning = [&](Host& base) {
            auto entry = tx(3 * side, "entry");
            entry.trigger = no::Limit{seen_from(side, 99)};
            put(base, entry);
        };
        host.notification = [&](Host& base, const no::ExecutionAppliedEvent&) {
            if (trails.size() < 3) trails.push_back(put(base, close_behind(no::Trail{0.0})));
        };
        REQUIRE(host.configure_native(spec("trail-zero-notices")).status == NativeSetupStatus::Applied);
        // In at 99, halfway down to 98.
        const auto bars = path_bars(side, {kFlat, {100, 100, 98, 98}});
        host.run(bars.data(), int(bars.size()));
        completed(host);

        const auto applied = events<no::ExecutionAppliedEvent>(host);
        REQUIRE(applied.size() == 4 && trails.size() == 3);
        for (const auto& trail : trails) {
            const auto* exit = applied_for(applied, trail);
            REQUIRE(exit != nullptr);
            CHECK(exit->resolved_price == seen_from(side, 99));
            CHECK(exit->cursor.point.interval_index == 1);
            CHECK(exit->cursor.t == 0.5);
        }
        CHECK(host.physical_position().signed_units == 0.0);
    }
}

// On prints every price is one of its own, so the ride ends at the first one beyond the best.
void a_print_beyond_the_best_price_ends_the_ride() {
    struct Row { NativePriceGrid grid; double best, at_the_best, beyond, price; };
    for (const double side : {1.0, -1.0}) {
        for (const auto& row : {
                 Row{NativePriceGrid::None, 102, 102, 101.5, 101.5},
                 // On a grid of 1 the best is 102, which is the tick of 101.60 as well. The tick
                 // of 101.40 is 101.
                 Row{NativePriceGrid::QuantizeFillsAndTriggers, 102.4, 101.6, 101.4, 101}}) {
            Host host;
            auto setup = spec("trail-zero-prints");
            setup.close_execution = NativeCloseExecution::NextEligiblePoint;
            setup.price_grid = row.grid;
            setup.price_tick = 1;
            REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
            const Bar warmup{100, 100, 100, 100, 1, T - 60000};
            REQUIRE(host.stream_begin(&warmup, 1, "1", "1"));
            std::uint64_t prints = 0;
            const auto print = [&](double price) {
                ++prints;
                REQUIRE(host.stream_push_tick({T + int64_t(prints), prints, seen_from(side, price), 1}));
            };
            print(100);
            put(host, tx(side, "entry"));
            print(100);
            const auto trail = put(host, close_behind(no::Trail{0.0}));
            print(row.best);
            print(row.at_the_best);
            CHECK(host.physical_position().signed_units == side);
            print(row.beyond);
            CHECK(host.physical_position().signed_units == 0);
            const auto applied = events<no::ExecutionAppliedEvent>(host);
            REQUIRE(applied.size() == 2);
            const auto* exit = applied_for(applied, trail);
            REQUIRE(exit != nullptr);
            CHECK(exit->resolved_price == seen_from(side, row.price));
            CHECK(exit->cursor.point.effective_time_ms == T + int64_t(prints));
            REQUIRE(host.stream_end(false));
        }
    }
}

// A trail runs one point behind its best of 104.50, the close of the fifth bar. It is replaced
// in the calculation there and keeps that best price. The seventh bar opens at its best of
// 107.50 and goes down to 106.
void a_running_trail_gets_a_distance_of_zero() {
    for (const double side : {1.0, -1.0}) {
        for (const bool keep_handle : {false, true}) {
            // The second one is too small to move the stop away from the best price.
            for (const double distance : {0.0, 1e-20}) {
                TrailHost host;
                host.trail = no::Trail{1.0};
                host.arm(side);
                host.calculation = [&](Host& base) {
                    if (base.calculations != 5) return;
                    const auto result = base.replace(host.exit, close_behind(no::Trail{distance}),
                                                     no::ReplaceOptions{true, keep_handle});
                    REQUIRE(result.status == no::ReplaceStatus::Replaced && result.successor);
                    host.exit = *result.successor;
                    const auto state = base.trail_state(host.exit);
                    REQUIRE(state.has_value());
                    CHECK(state->activated);
                    CHECK(state->best_price == seen_from(side, 104.5));
                    CHECK(state->current_level == state->best_price);
                };
                REQUIRE(host.configure_native(spec("trail-zero-replace")).status
                        == NativeSetupStatus::Applied);
                const auto bars = path_bars(side, {kFlat, kFlat, kFlat, {100, 102.5, 100, 102.5},
                    {102.5, 104.5, 102.5, 104.5}, {104.5, 107.5, 104.5, 107.5}, {107.5, 107.5, 106, 106}});
                host.run(bars.data(), int(bars.size()));
                check_ride_end(host, host.exit, seen_from(side, 107.5), 6);
            }
        }
    }
}

// A submit and a replace refuse a distance below zero in both spellings, and the trail
// that stands goes on: one tick behind the best, and a price at its stop meets it.
void a_trail_has_no_distance_below_zero() {
    for (const double side : {1.0, -1.0}) {
        const double start = 100 + side;
        TrailHost host;
        host.beginning = [&](Host& base) {
            host.entry = put(base, tx(side, "entry"));
            host.exit = put(base, close_behind(no::Trail{0.0, start, no::TrailTicks{1.0}}));
            // expectation corrected: a trail with a distance of zero is refused -> accepted, because
            // docs/pages/native-engine.md says "A trail with a distance of zero is legal".
            for (const auto& trail : {no::Trail{-1.0, start}, no::Trail{0.0, start, no::TrailTicks{-1.0}}}) {
                const auto sent = base.submit(close_behind(trail));
                CHECK(sent.status == no::SubmitStatus::Rejected && !sent.handle);
                CHECK(sent.reason == no::RequestRejectReason::InvalidTrigger);
                const auto replaced = base.replace(host.exit, close_behind(trail));
                CHECK(replaced.status == no::ReplaceStatus::ReplaceRejected && !replaced.successor);
                CHECK(replaced.reason == no::RequestRejectReason::InvalidTrigger);
            }
        };
        auto setup = spec("trail-distance");
        setup.price_tick = 1.0;
        run(host, setup, {100.0, 100 + side * 2, 100 + side * 4, 100 + side * 3});
        completed(host);

        const auto applied = events<no::ExecutionAppliedEvent>(host);
        REQUIRE(applied.size() == 2);
        const auto* exit = applied_for(applied, host.exit);
        REQUIRE(exit != nullptr);
        CHECK(exit->resolved_price == 100 + side * 3);
        CHECK(exit->cursor.point.interval_index == 3);
        CHECK(host.physical_position().signed_units == 0.0);
    }
}

// 6. Replacement keeps the running extreme only when asked to.
void replace_retains_trigger_state_on_request() {
    auto probe = [](bool retain) {
        TrailHost host;
        host.trail = no::Trail{0.02, 100.5};
        host.arm();
        std::optional<NativeTrailState> after_replace;
        bool replaced = false;
        host.calculation = [&](Host& base) {
            if (replaced || base.native_working_requests().empty()) return;
            const auto before = base.trail_state(host.exit);
            if (!before || !before->activated || before->best_price < 102.0) return;
            replaced = true;
            no::Request successor{no::Reduce{no::ExplicitUnits{1.0}}, "trail", ""};
            successor.trigger = no::Trail{0.02, 100.5};
            const auto result = base.replace(host.exit, successor,
                                             no::ReplaceOptions{retain});
            REQUIRE(result.status == no::ReplaceStatus::Replaced && result.successor);
            host.exit = *result.successor;
            after_replace = base.trail_state(host.exit);
        };
        REQUIRE(host.configure_native(spec("l7-trail-retain")).status
                == NativeSetupStatus::Applied);
        const auto bars = flat_bars({100.0, 101.0, 102.0, 102.0});
        host.run(bars.data(), int(bars.size()));
        CHECK(replaced);
        completed(host);
        return after_replace;
    };

    const auto retained = probe(true);
    REQUIRE(retained.has_value());
    CHECK(retained->activated);
    near(retained->best_price, 102.0);
    near(retained->current_level, 101.98);

    const auto reset = probe(false);
    REQUIRE(reset.has_value());
    CHECK(!reset->activated);
    CHECK(reset->best_price == 0.0);
    CHECK(reset->current_level == 0.0);
}

// 7. TWIN: the builder emits exactly the legs a host would submit by hand.
void submit_bracket_twins_the_hand_written_legs() {
    const auto bars = flat_bars({100.0, 101.0, 102.0});
    auto legs = [] {
        std::vector<no::Request> rows;
        no::Request take_profit{no::Reduce{no::OwnerOpenedUnits{}}, "tp", "bracket"};
        take_profit.trigger = no::Limit{102.0};
        no::Request stop_loss{no::Reduce{no::OwnerOpenedUnits{}}, "sl", "bracket"};
        stop_loss.trigger = no::Stop{98.0};
        no::Request trail{no::Reduce{no::OwnerOpenedUnits{}}, "tr", "bracket"};
        trail.trigger = no::Trail{0.02, 101.0};
        rows.push_back(std::move(take_profit));
        rows.push_back(std::move(stop_loss));
        rows.push_back(std::move(trail));
        return rows;
    }();

    Host built;
    tk::BracketReceipt receipt;
    built.beginning = [&](Host& base) {
        tk::BracketSpec spec_rows;
        spec_rows.parent = put(base, tx(1.0, "entry"));
        spec_rows.take_profit = legs[0];
        spec_rows.stop_loss = legs[1];
        spec_rows.trail = legs[2];
        receipt = tk::submit_bracket(base, spec_rows);
    };
    REQUIRE(built.configure_native(spec("l7-bracket")).status == NativeSetupStatus::Applied);
    built.run(bars.data(), int(bars.size()));

    Host manual;
    manual.beginning = [&](Host& base) {
        const auto parent = put(base, tx(1.0, "entry"));
        std::int64_t cohort = 1;
        for (const auto& leg : legs) {
            no::Request request = leg;
            request.owner = no::WaitForApplied{parent};
            request.group = no::Member{parent.incarnation, cohort++,
                                       no::GroupEffect::Cancel};
            put(base, request);
        }
    };
    REQUIRE(manual.configure_native(spec("l7-bracket")).status == NativeSetupStatus::Applied);
    manual.run(bars.data(), int(bars.size()));

    REQUIRE(receipt.take_profit && receipt.stop_loss && receipt.trail);
    const auto built_events = built.native_events(0);
    const auto manual_events = manual.native_events(0);
    REQUIRE(built_events.size() == manual_events.size());
    for (std::size_t i = 0; i < built_events.size(); ++i) {
        CHECK(built_events[i].kind == manual_events[i].kind);
        CHECK(built_events[i].ordinal == manual_events[i].ordinal);
        CHECK(built_events[i].command.has_value() == manual_events[i].command.has_value());
        if (built_events[i].command && manual_events[i].command) {
            CHECK(built_events[i].command->index() == manual_events[i].command->index());
        }
    }
    CHECK(built.native_continuation_hash() == manual.native_continuation_hash());

    // Rule 11: the prices of one bracket compete for the same unit.
    // expectation corrected: OwnerGone -> Group, because the target cancels
    // both working stops before the fill removes their lot.
    const auto applied = events<no::ExecutionAppliedEvent>(built);
    REQUIRE(applied.size() == 2);
    CHECK(applied[1].handle() == *receipt.take_profit);
    near(applied[1].resolved_price, 102.0);
    const auto cancelled = events<no::CancelledEvent>(built);
    REQUIRE(cancelled.size() == 2);
    const no::EventId cause{applied[1].handle().run, applied[1].ordinal};
    CHECK(cancelled[0].handle() != cancelled[1].handle());
    for (const auto& row : cancelled) {
        CHECK(row.handle() == *receipt.stop_loss || row.handle() == *receipt.trail);
        CHECK(row.reason == no::CancelReason::Group);
        CHECK(row.cause == cause);
    }
    CHECK(built.native_working_requests().empty());
    completed(built);
    completed(manual);
}

}  // namespace

int main() {
    test("working snapshot tracks the live book", working_snapshot_tracks_the_live_book);
    test("bulk cancellation is exact", bulk_cancellation_is_exact);
    test("label cancellation is exact", label_cancellation_is_exact);
    test("anchored stop arms at the owner fill", anchored_stop_arms_at_the_owner_fill);
    test("tick offset matches the price offset", tick_offset_matches_the_price_offset);
    test("part of a tick counts", part_of_a_tick_counts);
    test("computed count keeps its last tick", computed_count_keeps_its_last_tick);
    test("one tick offset waits for the stop", one_tick_offset_waits_for_the_stop);
    test("a trail with a distance of zero rides the best price",
         a_trail_with_a_distance_of_zero_rides_the_best_price);
    test("a child with a distance of zero rides from its entry",
         a_child_with_a_distance_of_zero_rides_from_its_entry);
    test("a trail sent in the notice of another leaves the same price",
         a_trail_sent_in_the_notice_of_another_leaves_the_same_price);
    test("a print beyond the best price ends the ride", a_print_beyond_the_best_price_ends_the_ride);
    test("a running trail gets a distance of zero", a_running_trail_gets_a_distance_of_zero);
    test("a trail has no distance below zero", a_trail_has_no_distance_below_zero);
    test("replace retains trigger state on request", replace_retains_trigger_state_on_request);
    test("submit_bracket twins the hand written legs",
         submit_bracket_twins_the_hand_written_legs);
    std::printf("L7 native order ergonomics: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
