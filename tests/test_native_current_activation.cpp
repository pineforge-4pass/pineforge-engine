#include "../src/native_execution_consumer.hpp"
#include "native_current_fixture.hpp"

using namespace r4_test;

namespace {
struct ActivationHost : Host {
    NativeExecutionConsumer& consumer() {
        return as_native_consumer(execution_consumer());
    }
};

void refused_unchanged(ActivationHost& host, no::RequestHandle handle,
                       NativeCurrentRefusal expected) {
    const auto before = host.native_continuation_hash();
    const auto count = host.native_events(0).size();
    CHECK(host.consumer().activate_current_stop_limit(host, handle) == expected);
    CHECK(host.native_continuation_hash() == before);
    CHECK(host.native_events(0).size() == count);
}

void current_activation(bool prepared, bool buy, NativePriceGrid grid,
                        NativeGridRounding rounding) {
    ActivationHost host;
    host.consumer().set_direct_mutation(!prepared);
    auto settings = spec("current-activation");
    settings.price_grid = grid;
    settings.grid_rounding = rounding;
    // C=100 and tick=.01: an equality stop is reached; one tick farther in
    // the stop direction is not. The limit two ticks away cannot fill here.
    const double sign = buy ? 1 : -1;
    const double stop = 100;
    const double limit = (100/settings.price_tick - sign*2)*settings.price_tick;
    refused_unchanged(host, {}, NativeCurrentRefusal::NoExecutionContext);
    host.calculation = [&](Host& base) {
        auto& h = static_cast<ActivationHost&>(base);
        auto request = tx(sign);
        request.trigger = no::StopLimit{stop, limit};
        const auto target = put(h, request);
        const auto unrelated = put(h, request);
        auto missed = request;
        missed.trigger = no::StopLimit{stop + sign*settings.price_tick, limit};
        const auto unreached = put(h, missed);
        auto pure_limit = request;
        pure_limit.trigger = no::Limit{limit};
        const auto limit_target = put(h, pure_limit);
        auto pure_stop = request;
        pure_stop.trigger = no::Stop{stop};
        const auto stop_target = put(h, pure_stop);
        const auto market_target = put(h, tx(sign));

        refused_unchanged(h, {}, NativeCurrentRefusal::InvalidHandle);
        refused_unchanged(h, limit_target, NativeCurrentRefusal::UnsupportedRequest);
        refused_unchanged(h, stop_target, NativeCurrentRefusal::UnsupportedRequest);
        refused_unchanged(h, market_target, NativeCurrentRefusal::UnsupportedRequest);
        refused_unchanged(h, unreached, NativeCurrentRefusal::UnsupportedRequest);
        const auto pending = h.consumer().request_core().hold_live(unreached);
        REQUIRE(pending);
        CHECK(std::holds_alternative<no::StopLimitPending>(pending->trigger_state));

        const auto before = events<no::ActivatedEvent>(h).size();
        const auto hash_before = h.native_continuation_hash();
        REQUIRE(!h.consumer().activate_current_stop_limit(h, target));
        const auto live = h.consumer().request_core().hold_live(target);
        REQUIRE(live);
        CHECK(std::holds_alternative<no::StopLimitLive>(live->trigger_state));
        const auto other = h.consumer().request_core().hold_live(unrelated);
        REQUIRE(other);
        CHECK(std::holds_alternative<no::StopLimitPending>(other->trigger_state));
        const auto activated = events<no::ActivatedEvent>(h);
        REQUIRE(activated.size() == before + 1);
        CHECK(activated.back().kind == no::ActivationKind::StopLimit);
        CHECK(activated.back().cursor.point.provenance == NativePriceProvenance::CurrentExecution);
        CHECK(activated.back().cursor.point.ordinal > live->birth().acceptance_ordinal);
        CHECK(h.native_continuation_hash() != hash_before);
        CHECK(events<no::ExecutionAppliedEvent>(h).empty());
        CHECK(h.physical_position().signed_units == 0);

        const auto once = h.native_continuation_hash();
        const auto journal = h.native_events(0).size();
        // Exercise the host forwarder too: an already-live target is a no-op.
        CHECK(!h.activate_current_stop_limit(target));
        CHECK(h.native_continuation_hash() == once);
        CHECK(h.native_events(0).size() == journal);
        CHECK(events<no::ActivatedEvent>(h).size() == before + 1);
        for (const auto handle : {target, unrelated, unreached, limit_target,
                                  stop_target, market_target})
            h.cancel(handle);
        refused_unchanged(h, target, NativeCurrentRefusal::NotWorking);
    };
    run(host, settings, {100});
    completed(host);
    CHECK(host.notified.empty());
}

void ordinary_confirmed_close_stays_refused(bool prepared) {
    no::WorkingRequestCore core({"ordinary-close", 1});
    std::uint64_t incarnation = 1, ordinal = 1;
    auto request = tx(1);
    request.trigger = no::StopLimit{100, 99};
    const auto accepted = core.submit(request, 0, incarnation, ordinal);
    REQUIRE(accepted.handle);
    no::MatchCursor cursor;
    cursor.point.ordinal = ordinal++;
    cursor.point.effective_time_ms = 1000;
    cursor.point.provenance = NativePriceProvenance::AfterCalculationClose;
    cursor.point.path_phase = NativePathPhase::Close;
    cursor.point.completion = NativeCompletionKind::Confirmed;
    const auto size = core.history().size();
    const auto next = ordinal;
    const no::ActivateStopLimit hit{cursor, 100};
    if (prepared) {
        const auto result = core.prepare_trigger(*accepted.handle, hit,
            no::DriverEligibilityClass::ConfirmedAfterCalculationClose, ordinal);
        REQUIRE(std::holds_alternative<no::NoChange>(result));
        CHECK(std::get<no::NoChange>(result).reason == no::NoChangeReason::NotEligible);
    } else {
        const auto result = core.apply_trigger(*accepted.handle, hit,
            no::DriverEligibilityClass::ConfirmedAfterCalculationClose, ordinal);
        REQUIRE(std::holds_alternative<no::NoChange>(result));
        CHECK(std::get<no::NoChange>(result).reason == no::NoChangeReason::NotEligible);
    }
    CHECK(core.history().size() == size);
    CHECK(ordinal == next);
    CHECK(std::holds_alternative<no::StopLimitPending>(
        core.find_live(*accepted.handle)->trigger_state));
}

// "A stop-limit whose stop is reached becomes a limit at the back of the queue, each time the round collects."
void activation_joins_the_limit_queue(bool prepared, bool standing) {
    ActivationHost host;
    host.consumer().set_direct_mutation(!prepared);
    const auto place_limit = [standing](Host& h) {
        auto request = tx(1, standing ? "standing" : "later");
        request.trigger = no::Limit{99};
        request.fill_priority = no::fill_point_priority(request.trigger, true);
        if (standing) request.call_ordinal = 1001;
        put(h, request);
    };
    host.beginning = [=](Host& h) {
        auto request = tx(1, "armed");
        request.trigger = no::StopLimit{100, 99};
        request.fill_priority = no::fill_point_priority(request.trigger, true);
        if (standing) request.call_ordinal = 1000;
        put(h, request);
        if (standing) place_limit(h);
    };
    host.calculation = [=](Host& h) {
        if (h.calculations != 1) return;
        REQUIRE(events<no::ActivatedEvent>(h).size() == 1);
        if (!standing) place_limit(h);
    };
    run(host, spec("limit-queue"), {100, 99});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills.front().request().label == (standing ? "standing" : "armed"));
    CHECK(fills.back().request().label == (standing ? "armed" : "later"));
    CHECK(fills[standing ? 1 : 0].request().call_ordinal == (standing ? 1000u : 0u));
}

void activation_keeps_other_limits_cancellable(bool prepared) {
    ActivationHost host;
    host.consumer().set_direct_mutation(!prepared);
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        auto order = tx(1);
        order.trigger = no::StopLimit{100, 98};
        const auto y = put(h, order);
        order.trigger = no::StopLimit{100, 99};
        const auto x = put(h, order);
        auto resting = tx(1);
        resting.trigger = no::Limit{97};
        const auto ahead = put(h, resting);
        REQUIRE(!h.activate_current_stop_limit(x));

        // Keep X behind a newer handle in the first half of a 17-row book.
        for (int i = 0; i < 14; ++i) put(h, resting);
        // X and 41 cancelled limits leave 42 entries. Y makes 43, over 2*17 + 8.
        for (int i = 0; i < 41; ++i) {
            const auto temporary = put(h, order);
            REQUIRE(!h.activate_current_stop_limit(temporary));
            REQUIRE(h.cancel(temporary).status == no::CancelStatus::Cancelled);
        }
        REQUIRE(!h.activate_current_stop_limit(y));
        CHECK(h.cancel(x).status == no::CancelStatus::Cancelled);
        // If X survived the cancel, it now stands first when its limit trades.
        REQUIRE(h.cancel(ahead).status == no::CancelStatus::Cancelled);
    };
    run(host, spec("cancel-after-activation"), {100, 99});
    completed(host);
    CHECK(host.calculations == 2);
    CHECK(events<no::ExecutionAppliedEvent>(host).empty());
}

// "The buys fill, one after the other, then the sells."
void collect_before_trading(bool prepared) {
    ActivationHost host;
    host.consumer().set_direct_mutation(!prepared);
    host.beginning = [](Host& h) {
        auto sell = tx(-1, "sell");
        sell.fill_priority = no::fill_point_priority(sell.trigger, false);
        put(h, sell);
        auto buy = tx(1, "easy");
        buy.trigger = no::Stop{98};
        buy.fill_priority = no::fill_point_priority(buy.trigger, true);
        put(h, buy);
        buy.label = "hard";
        buy.trigger = no::Stop{99};
        put(h, buy);
        buy.label = "limit";
        buy.trigger = no::StopLimit{100, 100};
        buy.fill_priority = no::fill_point_priority(buy.trigger, true);
        put(h, buy);
        auto first = tx(1, "buy");
        first.fill_priority = no::fill_point_priority(first.trigger, true);
        put(h, first);
    };
    run(host, spec("collect-first"), {100});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 5);
    const auto activations = events<no::ActivatedEvent>(host);
    REQUIRE(activations.size() == 3);
    CHECK(activations.front().kind == no::ActivationKind::StopLimit);
    CHECK(activations.front().ordinal < fills.front().ordinal);
    const char* order[] = {"buy", "hard", "easy", "sell", "limit"};
    for (std::size_t i = 0; i < fills.size(); ++i) {
        CHECK(fills[i].request().label == order[i]);
        CHECK(fills[i].resolved_price == 100 && fills[i].filled_working == 1);
    }
}

// "When nothing is left, ONE limit that's reached fills, buys first, then the one that's harder to reach, then the queue, with the units it has now; and everything starts again."
void queue_uses_one_clock(bool prepared) {
    ActivationHost host;
    host.set_syminfo_metadata("pricescale", 1);
    host.consumer().set_direct_mutation(!prepared);
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        auto r = tx(1, "first");
        r.trigger = no::Limit{10.8};
        r.group = no::Member{1, 1, no::GroupEffect::Cancel};
        put(h, r);
        r.label = "second";
        r.trigger = no::Limit{10.2};
        r.group = no::Member{1, 2, no::GroupEffect::Cancel};
        r.call_ordinal = 1;
        put(h, r);
    };
    auto setup = spec("equal-levels");
    setup.price_tick = 1;
    run(host, setup, {12, 10.6, 10});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].request().label == "first");
    // derived from the declared-tick rule: both limits wait for 10, then queue order wins.
    CHECK(fills[0].cursor.point.interval_index == 2);
    CHECK(fills[0].resolved_price == 10);
}

// The main line uses the live queue to break a price tie.
void equal_limits_keep_queue_order() {
    Host host;
    host.beginning = [](Host& h) {
        auto order = tx(1, "older");
        order.trigger = no::Limit{99};
        order.fill_priority = no::fill_point_priority(order.trigger, true);
        order.call_ordinal = 2;
        put(h, order);
        order.label = "newer";
        order.call_ordinal = 1;
        put(h, order);
    };
    run(host, spec("limit-tie"), {99});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2); // One unit at each turn: 1 + 1 = 2.
    CHECK(fills[0].request().label == "older");
    CHECK(fills[1].request().label == "newer");
}

// The main line counts slippage on the same ladder as the signal.
void signal_keeps_its_tick() {
    Host host;
    auto setup = spec("signal-tick");
    setup.price_tick = 1;
    setup.slippage_ticks = 2;
    setup.quantity_grid = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        no::Sized size{no::Side::Long, no::CashValue{200}, no::SizeTime::AtAcceptance,
                       no::SizePrice::SignalOnTick};
        put(h, {size, "buy", ""});
    };
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    const double boundary = 100, ticks[] = {1, 5};
    host.set_price_tick_table(&boundary, ticks, 1);
    const Bar bars[] = {{99, 99, 99, 99, 1, T}, {99, 99, 99, 99, 1, T + 60000}};
    host.run(bars, 2);
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 1);
    // 99 + 2 ticks = 101; floor(200 / 101) = 1.
    CHECK(fills[0].opened_units == 1);
}

void quantized_reachedness(bool prepared, bool buy, NativePriceGrid grid,
                          NativeGridRounding rounding) {
    ActivationHost host;
    host.consumer().set_direct_mutation(!prepared);
    auto settings = spec("quantized-current-activation");
    settings.price_grid = grid;
    settings.grid_rounding = rounding;
    const double sign = buy ? 1 : -1;
    // The print is six tenths of a tick toward the stop.
    const double quote = 100 + sign*settings.price_tick*0.6;
    const double stop = (100/settings.price_tick + sign)*settings.price_tick;
    host.calculation = [&](Host& base) {
        auto& h = static_cast<ActivationHost&>(base);
        auto request = tx(sign);
        request.trigger = no::StopLimit{stop, 100 - sign*settings.price_tick*2};
        const auto target = put(h, request);
        // derived from the declared-tick rule: every setting reaches the stop tick.
        REQUIRE(!h.consumer().activate_current_stop_limit(h, target));
        const auto row = h.consumer().request_core().hold_live(target);
        REQUIRE(row);
        CHECK(std::holds_alternative<no::StopLimitLive>(row->trigger_state));
        CHECK(events<no::ActivatedEvent>(h).size() == 1);
        h.cancel(target);
    };
    run(host, settings, {quote});
    completed(host);
}

void trail_arm_uses_the_run_grid(bool prepared, bool buy, NativePriceGrid grid,
                                 NativeGridRounding rounding) {
    ActivationHost host;
    host.set_syminfo_metadata("pricescale", 4);
    host.set_syminfo_metadata("minmove", 1);
    host.consumer().set_direct_mutation(!prepared);
    auto setup = spec("trail-arm-grid");
    setup.price_tick = 0.25;
    setup.price_grid = grid;
    setup.grid_rounding = rounding;
    const double side = buy ? -1.0 : 1.0;
    const double arm = 100 + side * 0.50;
    std::optional<no::RequestHandle> leg;
    std::optional<NativeTrailState> state;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(side));
        if (h.calculations == 2) {
            auto request = reduce(1);
            request.trigger = no::Trail{1, arm};
            leg = put(h, request);
        }
        if (h.calculations == 3 && leg) state = h.trail_state(*leg);
    };
    // derived from the declared-tick rule: the last print reaches the start
    // tick without jumping past it, so the start tick is the first best.
    run(host, setup, {100, 100, 100 + side * 0.40});
    completed(host);
    REQUIRE(state);
    REQUIRE(state->activated);
    CHECK(state->best_price == arm);
    CHECK(state->current_level == arm - side);
}

void unknown_grid_refuses_activation(NativeGridRounding rounding) {
    ActivationHost host;
    auto settings = spec("current-activation");
    settings.price_grid = static_cast<NativePriceGrid>(3);
    settings.grid_rounding = rounding;
    const auto setup = host.configure_native(settings);
    CHECK(setup.status == NativeSetupStatus::Failed);
    CHECK(setup.validation.error == NativeRunSpecError::UnknownPriceGrid);
    CHECK(setup.validation.field == NativeRunSpecField::PriceGrid);
    CHECK(host.calculations == 0);
    CHECK(events<no::ActivatedEvent>(host).empty());
}

void bound_levels(bool prepared, bool buy) {
    ActivationHost host;
    host.consumer().set_direct_mutation(!prepared);
    auto settings = spec("bound-levels");
    settings.price_grid = NativePriceGrid::QuantizeFillsAndTriggers;
    settings.price_tick = 0.25;
    host.calculation = [&](Host& h) {
        const auto opening = put(h, tx(buy ? -1 : 1));
        const auto fill = apply(h, opening);
        auto close = reduce(1);
        close.owner = no::BindOpening{opening, fill.cycle_after};
        close.trigger = no::StopLimit{100.125, 100.125};
        const auto handle = put(h, close);
        const auto live = host.consumer().request_core().hold_live(handle);
        const auto* pair = live ? std::get_if<no::StopLimit>(&live->request().trigger) : nullptr;
        if (!pair)
            std::fprintf(stderr, "NOT COMPARED: expected one live stop-limit, got %s\n",
                         live ? "another trigger" : "no live order");
        REQUIRE(pair);
        // Derived from rule 12a (machine play); no TradingView reading
        // The grid tests the path while the order keeps both submitted levels.
        CHECK(pair->stop == 100.125);
        CHECK(pair->limit == 100.125);
        h.cancel(handle);
    };
    run(host, settings, {100});
    completed(host);
    CHECK(host.calculations == 1);
}
} // namespace

int main() {
    test("equal limits keep queue order", equal_limits_keep_queue_order);
    test("signal keeps its tick", signal_keeps_its_tick);
    for (const auto rounding : {NativeGridRounding::HalfUp, NativeGridRounding::Directional})
        test("unknown grid is refused before activation", [&] { unknown_grid_refuses_activation(rounding); });
    for (const bool prepared : {false, true}) {
        test("ungridded limits keep their levels", [&] { queue_uses_one_clock(prepared); });
        for (const bool buy : {false, true})
            test("bound close keeps both trigger levels", [&] { bound_levels(prepared, buy); });
        for (const bool buy : {false, true})
            for (const auto grid : {NativePriceGrid::None, NativePriceGrid::QuantizeFills,
                                    NativePriceGrid::QuantizeFillsAndTriggers})
                for (const auto rounding : {NativeGridRounding::HalfUp, NativeGridRounding::Directional}) {
                    test("current stop-limit activation", [&] {
                        current_activation(prepared, buy, grid, rounding);
                    });
                    test("trail arm uses the run grid", [&] {
                        trail_arm_uses_the_run_grid(prepared, buy, grid, rounding);
                    });
                    test("current stop-limit grid reachedness", [&] {
                        quantized_reachedness(prepared, buy, grid, rounding);
                    });
                }
        test("ordinary confirmed close refuses activation", [&] {
            ordinary_confirmed_close_stays_refused(prepared);
        });
        test("a standing limit precedes the armed limit", [&] {
            activation_joins_the_limit_queue(prepared, true);
        });
        test("an armed limit precedes a later limit", [&] {
            activation_joins_the_limit_queue(prepared, false);
        });
        test("activating a stop-limit keeps other limits cancellable", [&] {
            activation_keeps_other_limits_cancellable(prepared);
        });
        test("collect before trading", [&] {
            collect_before_trading(prepared);
        });
    }
    return failures ? 1 : 0;
}
