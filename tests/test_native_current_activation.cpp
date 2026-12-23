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

void current_activation(bool buy, NativePriceGrid grid, NativeGridRounding rounding) {
    ActivationHost host;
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

// docs/order-machine.md: "Fill the orders reached here" and "With
// `process_orders_on_close`, run a second round at the close."
void ordinary_confirmed_close_activates() {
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
    // expectation corrected: NoChange (NotEligible) -> Installed, because the
    // round at a confirmed close turns a reached stop-limit into a limit too.
    const auto result = core.apply_trigger(*accepted.handle, hit, ordinal);
    REQUIRE(std::holds_alternative<no::Installed>(result));
    // expectation corrected: no event -> one, because the order became a limit.
    REQUIRE(core.history().size() == size + 1);
    const auto* activated = std::get_if<no::ActivatedEvent>(&core.history().back());
    REQUIRE(activated);
    CHECK(activated->kind == no::ActivationKind::StopLimit && activated->ordinal == next);
    // expectation corrected: StopLimitPending -> StopLimitLive, for the same reason.
    CHECK(std::holds_alternative<no::StopLimitLive>(
        core.find_live(*accepted.handle)->trigger_state));
}

// docs/pages/native-engine.md, "Native requests": "Behind a bar's closing calculation only
// market orders trade: an order at a price has its first turn at the next opening".
void priced_orders_wait_behind_the_closing_calculation() {
    ActivationHost host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        auto request = tx(1, "limit");
        request.trigger = no::Limit{101};
        put(h, request);
        request.label = "stop";
        request.trigger = no::Stop{99};
        put(h, request);
    };
    // The close is 100: below the buy limit and above the buy stop.
    run(host, spec("closing-round"), {100, 100});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    for (const auto& fill : fills) {
        // expectation corrected: AfterCalculationClose -> the opening of the next bar, because
        // of the page's sentence above. Version 1.16.0 did the same.
        CHECK(fill.cursor.point.provenance == NativePriceProvenance::ModeledOHLCOpen);
        CHECK(fill.interval_index() == 1);
        CHECK(fill.resolved_price == 100);
    }
}

// docs/pages/native-engine.md, "Native requests": "In every round a program's orders go one at a
// time: of those that can trade there, the one that was sent first, whatever its kind".
// A stop-limit that has met its stop keeps the number of its call.
void activation_keeps_its_place(bool standing) {
    ActivationHost host;
    const auto place_limit = [standing](Host& h) {
        auto request = tx(1, standing ? "standing" : "later");
        request.trigger = no::Limit{99};
        request.fill_priority = {5, 5};
        if (standing) request.call_ordinal = 1001;
        put(h, request);
    };
    host.beginning = [=](Host& h) {
        auto request = tx(1, "armed");
        request.trigger = no::StopLimit{100, 99};
        request.fill_priority = {5, 5};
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
    // expectation corrected: "standing", then "armed" -> "armed", then "standing", because the
    // stop-limit was sent first, as in 1.16.0.
    CHECK(fills.front().request().label == "armed");
    CHECK(fills.back().request().label == (standing ? "standing" : "later"));
    CHECK(fills.front().request().call_ordinal == (standing ? 1000u : 0u));
}

// include/pineforge/native_order.hpp, RequestDefinition::priority: "the number its command
// took". Meeting a stop is no command. The order keeps its handle, its number and its place
// in the program's list, and the next order's handle counts on from the last command.
void only_a_command_takes_a_number() {
    ActivationHost host;
    std::vector<no::RequestHandle> sent;
    host.beginning = [&](Host& h) {
        auto request = tx(1, "stop-limit");
        request.trigger = no::StopLimit{100, 99};
        sent.push_back(put(h, request));
        request = tx(1, "limit");
        request.trigger = no::Limit{90};
        sent.push_back(put(h, request));
    };
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        REQUIRE(events<no::ActivatedEvent>(h).size() == 1);
        const auto working = h.native_working_requests();
        REQUIRE(working.size() == 2);
        CHECK(working[0].definition->handle == sent[0] && working[0].definition->priority == 0);
        CHECK(working[1].definition->handle == sent[1]);
        auto next = tx(1, "next");
        next.trigger = no::Limit{50};
        CHECK(put(h, next).incarnation == sent[1].incarnation + 1);
    };
    // 100 meets the stop. The opening at 89 reaches both limits.
    run(host, spec("stop-met"), {100, 89});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].handle() == sent[0]);
    CHECK(fills[1].handle() == sent[1]);
}

// An order that got a new price under its own handle stands behind newer handles. When the
// numbers of orders that have left are dropped, it has to stay known.
void repricing_keeps_other_limits_cancellable() {
    ActivationHost host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        const auto limit = [](double price) {
            auto order = tx(1);
            order.trigger = no::Limit{price};
            return order;
        };
        const auto reprice = [&](const no::RequestHandle& order, double price) {
            no::ReplaceOptions options;
            options.keep_handle = true;
            REQUIRE(h.replace(order, limit(price), options).status == no::ReplaceStatus::Replaced);
        };
        const auto y = put(h, limit(97));
        const auto x = put(h, limit(97));
        const auto ahead = put(h, limit(97));
        reprice(x, 99);

        // Keep X behind a newer handle in the first half of a 17-row book.
        for (int i = 0; i < 14; ++i) put(h, limit(97));
        // X and 41 cancelled limits leave 42 entries. Y makes 43, over 2*17 + 8.
        for (int i = 0; i < 41; ++i) {
            const auto temporary = put(h, limit(97));
            reprice(temporary, 99);
            REQUIRE(h.cancel(temporary).status == no::CancelStatus::Cancelled);
        }
        reprice(y, 98);
        CHECK(h.cancel(x).status == no::CancelStatus::Cancelled);
        // If X survived the cancel, it now stands first when its limit trades.
        REQUIRE(h.cancel(ahead).status == no::CancelStatus::Cancelled);
    };
    run(host, spec("cancel-after-reprice"), {100, 99});
    completed(host);
    CHECK(host.calculations == 2);
    CHECK(events<no::ExecutionAppliedEvent>(host).empty());
}

// The orders trade as they were sent (docs/pages/native-engine.md, "Native requests"). Only the
// sale at market lets the later buy at market go first: "Among market orders a lower
// `fill_priority` goes first."
void one_opening_reaches_every_kind() {
    ActivationHost host;
    host.beginning = [](Host& h) {
        auto sell = tx(-1, "sell");
        sell.fill_priority = {3, 3};
        put(h, sell);
        auto buy = tx(1, "easy");
        buy.trigger = no::Stop{98};
        buy.fill_priority = {2, 2};
        put(h, buy);
        buy.label = "hard";
        buy.trigger = no::Stop{99};
        put(h, buy);
        buy.label = "limit";
        buy.trigger = no::StopLimit{100, 100};
        buy.fill_priority = {5, 5};
        put(h, buy);
        auto first = tx(1, "buy");
        first.fill_priority = {1, 1};
        put(h, first);
    };
    run(host, spec("collect-first"), {100});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 5);
    const auto activations = events<no::ActivatedEvent>(host);
    REQUIRE(activations.size() == 3);
    // expectation corrected: the stop-limit meets its stop before the first fill -> behind the
    // fourth, because "A turn that only starts a trail or meets the stop of a stop-limit is a
    // turn like any other" (the same page), and both stops were sent before it.
    CHECK(activations.back().kind == no::ActivationKind::StopLimit);
    CHECK(activations.back().ordinal > fills[3].ordinal);
    CHECK(activations.back().ordinal < fills[4].ordinal);
    // expectation corrected: buy, hard, easy, sell, limit -> buy, sell, easy, hard, limit, because
    // neither the side nor the distance of a price counts, as in 1.16.0.
    const char* order[] = {"buy", "sell", "easy", "hard", "limit"};
    for (std::size_t i = 0; i < fills.size(); ++i) {
        CHECK(fills[i].request().label == order[i]);
        CHECK(fills[i].resolved_price == 100 && fills[i].filled_working == 1);
    }
}

// Without a grid a print is compared with each limit as it was written: 10.6 reaches only
// the first one, 10 reaches both. The one sent first fills and ends the other.
void queue_uses_one_clock(double reached) {
    ActivationHost host;
    host.set_syminfo_metadata("pricescale", 1);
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
    run(host, setup, {12, reached});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].request().label == "first");
    // expectation corrected: no fill at 10.6 -> a fill there, because under `None` "the raw
    // print has to reach the level itself" (docs/pages/native-engine.md, "Price grid").
    CHECK(fills[0].cursor.point.interval_index == 1);
    CHECK(fills[0].resolved_price == reached);
}

// The main line uses the live queue to break a price tie.
void equal_limits_keep_queue_order() {
    Host host;
    host.beginning = [](Host& h) {
        auto order = tx(1, "older");
        order.trigger = no::Limit{99};
        order.fill_priority = {5, 5};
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

void quantized_reachedness(bool buy, NativePriceGrid grid, NativeGridRounding rounding) {
    ActivationHost host;
    auto settings = spec("quantized-current-activation");
    settings.price_grid = grid;
    settings.grid_rounding = rounding;
    const double sign = buy ? 1 : -1;
    // Raw C=100+sign*.006 misses stop=100+sign*.01 by .004.
    // Its tick is the stop's under both roundings.
    // Only the trigger-quantizing mode may activate.
    const double quote = 100 + sign*settings.price_tick*0.6;
    const double stop = (100/settings.price_tick + sign)*settings.price_tick;
    host.calculation = [&](Host& base) {
        auto& h = static_cast<ActivationHost&>(base);
        auto request = tx(sign);
        request.trigger = no::StopLimit{stop, 100 - sign*settings.price_tick*2};
        const auto target = put(h, request);
        if (grid == NativePriceGrid::QuantizeFillsAndTriggers) {
            REQUIRE(!h.consumer().activate_current_stop_limit(h, target));
            const auto row = h.consumer().request_core().hold_live(target);
            REQUIRE(row);
            CHECK(std::holds_alternative<no::StopLimitLive>(row->trigger_state));
            CHECK(events<no::ActivatedEvent>(h).size() == 1);
        } else {
            refused_unchanged(h, target, NativeCurrentRefusal::UnsupportedRequest);
            const auto row = h.consumer().request_core().hold_live(target);
            REQUIRE(row);
            CHECK(std::holds_alternative<no::StopLimitPending>(row->trigger_state));
            CHECK(events<no::ActivatedEvent>(h).empty());
        }
        h.cancel(target);
    };
    run(host, settings, {quote});
    completed(host);
}

// A stop at the very price of the call, 0.4 of a tick past a tick. With HalfUp a price counts for
// it from half a tick on, so this one alone would not reach it. It is reached all the same, as in
// version 1.16.0: "Reached: the level itself always is" (native_matching.hpp).
void own_level_is_reached(bool buy, NativePriceGrid grid, NativeGridRounding rounding) {
    ActivationHost host;
    auto settings = spec("own-level");
    settings.price_grid = grid;
    settings.grid_rounding = rounding;
    const double sign = buy ? 1 : -1;
    const double quote = 100 + sign*settings.price_tick*0.4;
    host.calculation = [&](Host& base) {
        auto& h = static_cast<ActivationHost&>(base);
        auto request = tx(sign);
        request.trigger = no::StopLimit{quote, 100 - sign*settings.price_tick*2};
        const auto target = put(h, request);
        CHECK(!h.consumer().activate_current_stop_limit(h, target));
        CHECK(events<no::ActivatedEvent>(h).size() == 1);
        h.cancel(target);
    };
    run(host, settings, {quote});
    completed(host);
}

void trail_arm_uses_the_run_grid(bool buy, NativePriceGrid grid, NativeGridRounding rounding) {
    ActivationHost host;
    host.set_syminfo_metadata("pricescale", 4);
    host.set_syminfo_metadata("minmove", 1);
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
    // expectation corrected: started under every grid -> only where levels are on the grid,
    // because the last print is short of the start and only its tick is there
    // (docs/pages/native-engine.md, "Price grid"). That tick is the first best.
    run(host, setup, {100, 100, 100 + side * 0.40});
    completed(host);
    REQUIRE(state);
    CHECK(state->activated == (grid == NativePriceGrid::QuantizeFillsAndTriggers));
    if (!state->activated) return;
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

void bound_levels(bool buy) {
    ActivationHost host;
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
    for (const double reached : {10.6, 10.0})
        test("ungridded limits keep their levels", [&] { queue_uses_one_clock(reached); });
    for (const bool buy : {false, true})
        test("bound close keeps both trigger levels", [&] { bound_levels(buy); });
    for (const bool buy : {false, true})
        for (const auto grid : {NativePriceGrid::None, NativePriceGrid::QuantizeFills,
                                NativePriceGrid::QuantizeFillsAndTriggers})
            for (const auto rounding : {NativeGridRounding::HalfUp, NativeGridRounding::Directional}) {
                test("current stop-limit activation", [&] {
                    current_activation(buy, grid, rounding);
                });
                test("trail arm uses the run grid", [&] {
                    trail_arm_uses_the_run_grid(buy, grid, rounding);
                });
                test("current stop-limit grid reachedness", [&] {
                    quantized_reachedness(buy, grid, rounding);
                });
                test("a stop is reached at its own level", [&] {
                    own_level_is_reached(buy, grid, rounding);
                });
            }
    test("ordinary confirmed close activates a stop-limit", ordinary_confirmed_close_activates);
    test("priced orders wait behind the closing calculation",
         priced_orders_wait_behind_the_closing_calculation);
    test("an armed limit precedes a limit sent behind it", [] { activation_keeps_its_place(true); });
    test("an armed limit precedes a later limit", [] { activation_keeps_its_place(false); });
    test("only a command takes a number", only_a_command_takes_a_number);
    test("re-pricing an order keeps other limits cancellable",
         repricing_keeps_other_limits_cancellable);
    test("one opening reaches every kind", one_opening_reaches_every_kind);
    return failures ? 1 : 0;
}
