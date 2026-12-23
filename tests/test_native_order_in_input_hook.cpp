// SPDX-License-Identifier: Apache-2.0
// The input hook hands the program a whole bar before that bar trades. A market
// order sent there trades at the bar's open, and its money is asked there: the
// close that the program has already read plays no part.
//
// docs/pages/native-engine.md, "Opening admission": "The kernel asks for the
// money at the fill of an opening, at the price and the rate of that fill",
// and "sending it asks for no money". Version 1.16.0 did the same.
//
// The account has 10,000, an initial margin of 1 and no fee. The bar opens at
// 100, where 99 units need 9,900 and trade, and 101 units need 10,100 and are
// refused. At its close they would need
//   at 105:  10,395 and 10,605, both too much,
//   at 101:   9,999 and 10,201, as at the open,
//   at  95:   9,405 and  9,595, both within the money.
//
// Red before: the money was asked at the close of the bar to come, when the
// order was sent, and what did not fit there was refused at once.
#include "native_current_fixture.hpp"

#include <pineforge/native_c_api.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

using namespace r4_test;

namespace {

// What has become of the one order.
struct End {
    double held = 0;
    std::vector<double> paid;  // the price of every fill
    int refused = 0;           // at the fill, for the money
};

struct Program final : Host {
    double units = 0;
    void on_native_input(const Bar&, const NativeInputContext&) override { put(*this, tx(units)); }
};

End in_cpp(double units, const Bar& bar) {
    auto setup = spec("order-in-input-hook");
    setup.initial_margin_fraction = 1;
    Program host;
    host.units = units;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    host.run(&bar, 1);
    completed(host);

    End end;
    end.held = host.physical_position().signed_units;
    for (const auto& fill : events<no::ExecutionAppliedEvent>(host)) end.paid.push_back(fill.resolved_price);
    for (const auto& refusal : events<no::MatchRejectedEvent>(host))
        end.refused += refusal.reason == no::MatchRejectReason::InitialMargin;
    return end;
}

struct Sender {
    pf_strategy_t host = nullptr;
    double units = 0;
    int answer = PF_NATIVE_E_STATE;
};

int send(void* user, const pf_bar_t*, std::int32_t, std::int32_t) {
    auto& sender = *static_cast<Sender*>(user);
    pf_native_request_v1 order{};
    order.struct_size = sizeof(order);
    order.version = PF_NATIVE_API_VERSION;
    order.intent = PF_NATIVE_INTENT_TRANSACT;
    order.intent_value = sender.units;
    order.label = "open";
    sender.answer = strategy_native_submit_v1(sender.host, &order, nullptr, nullptr);
    return 0;
}

End in_c(double units, const Bar& bar) {
    pf_native_run_spec_v1 setup{};
    setup.struct_size = sizeof(setup);
    setup.session_key = "order-in-input-hook";
    setup.run_number = 1;
    setup.input_tf = setup.script_tf = "1";
    setup.ticker = setup.tickerid = "TEST";
    setup.type = setup.currency = setup.basecurrency = "";
    setup.description = setup.volumetype = setup.chart_timezone = "";
    setup.timezone = "UTC";
    setup.session = "24x7";
    setup.initial_capital = 10000;
    setup.point_value = setup.account_fx = 1;
    setup.price_tick = .01;
    setup.allowed_open_directions = PF_NATIVE_OPEN_DIRECTIONS_BOTH;
    pf_native_run_spec_ext_v1 more{};
    more.struct_size = sizeof(more);
    more.version = PF_NATIVE_API_VERSION;
    more.present_mask = PF_NATIVE_SPEC_EXT_MARGIN | PF_NATIVE_SPEC_EXT_EVENT_RETENTION;
    more.margin_initial_long = more.margin_initial_short = 1;
    more.margin_call_multiple = 1;
    more.event_retention = PF_NATIVE_EVENT_RETENTION_FULL;

    Sender sender;
    sender.units = units;
    pf_native_callbacks_v1 hooks{};
    hooks.struct_size = sizeof(hooks);
    hooks.version = PF_NATIVE_API_VERSION;
    hooks.user = &sender;
    hooks.on_input = send;
    sender.host = strategy_native_host_create_v1(&hooks);
    REQUIRE(sender.host);
    const pf_bar_t bars[] = {{bar.open, bar.high, bar.low, bar.close, bar.volume, bar.timestamp}};
    CHECK(strategy_configure_native_ext_v1(sender.host, &setup, &more) == PF_NATIVE_OK);
    CHECK(strategy_native_run_v1(sender.host, bars, 1, nullptr) == PF_NATIVE_OK);
    CHECK(sender.answer == PF_NATIVE_OK);

    End end;
    CHECK(strategy_native_position_v1(sender.host, &end.held, nullptr, nullptr) == PF_NATIVE_OK);
    pf_native_event_v1 told[16]{};
    const int count = strategy_native_events_v1(sender.host, 0, told, 16);
    CHECK(count > 0);
    for (int i = 0; i < count; ++i) {
        if (told[i].kind == PF_NATIVE_EVENT_APPLIED) end.paid.push_back(told[i].resolved_price);
        end.refused += told[i].kind == PF_NATIVE_EVENT_MATCH_REJECTED
            && told[i].reason == PF_NATIVE_MATCH_REJECT_INITIAL_MARGIN;
    }
    strategy_native_host_free(sender.host);
    return end;
}

void the_close_plays_no_part(const char* surface, End (*play)(double, const Bar&), double units, double close) {
    char name[64];
    std::snprintf(name, sizeof(name), "%s, %g units, close %g", surface, units, close);
    test(name, [&] {
        const Bar bar{100, 106, std::min(99.0, close), close, 1, T};
        const End end = play(units, bar);
        const bool fits = std::abs(units) == 99;
        CHECK(end.held == (fits ? units : 0));
        CHECK(end.paid == std::vector<double>(fits ? 1 : 0, 100.0));
        CHECK(end.refused == (fits ? 0 : 1));
    });
}

// A bar can take several inputs. It is walked when the last of them has come: its opening and both
// corners carry the time of the first input, its close that of the end. An order from the hook of a
// later input is younger than the corners, so the way to the close is the first it can trade on.
//
// docs/pages/native-engine.md: "Each stretch begins with a look at its first price: an order at a
// price that was sent before the stretch began trades there if that price has reached it."
// Version 1.16.0 did the same.
//
// Red before: what the last corner had reached already was passed over. The order traded at the
// close, or not in that bar.
enum class Sent { WithThirdInput, WithSeriesBar, OnTheNextDay };

struct Late final : Host {
    Sent sent = Sent::WithThirdInput;
    no::Request order;
    // The bar of a day is closed by the first input of the next one.
    void on_native_input(const Bar&, const NativeInputContext& at) override {
        if (sent != Sent::WithSeriesBar && at.input_index == (sent == Sent::OnTheNextDay ? 3 : 2))
            put(*this, order);
    }
    // A bar of two inputs comes with the second of them.
    void on_native_timeframe_bar(const Bar&, const NativeTimeframeBarContext&) override {
        if (sent == Sent::WithSeriesBar) put(*this, order);
    }
};

// The way of the bar, and the order.
struct Way {
    const char* name;
    double open, corner, last_corner, close;
    double units;
    bool stop;  // or a limit
    double level;
};

void the_last_way_begins_with_a_look(const Way& way, Sent sent, int side) {
    char name[120];
    std::snprintf(name, sizeof(name), "%s%s%s", way.name,
                  sent == Sent::WithSeriesBar ? ", sent with a bar of a series"
                      : sent == Sent::OnTheNextDay ? ", sent with the next day's first input" : "",
                  side > 0 ? "" : ", mirrored");
    test(name, [&] {
        const bool day = sent == Sent::OnTheNextDay;
        const auto at = [&](double price) { return side > 0 ? price : 200 - price; };
        auto setup = spec("order-in-a-later-input");
        setup.input_tf = day ? "60" : "1";
        setup.script_tf = day ? "D" : "3";
        if (day) setup.session = "0900-1200";
        if (sent == Sent::WithSeriesBar) setup.subscriptions.push_back({"2", {}, false, false});
        const double corner = at(way.corner), last_corner = at(way.last_corner), close = at(way.close);
        setup.path_order = last_corner > corner ? NativePathOrder::LowFirst : NativePathOrder::HighFirst;

        // The first input goes the whole way, the others stand at the close.
        const std::int64_t step = day ? 3600000 : 60000, first = day ? T + 9 * step : T;
        std::vector<Bar> bars;
        bars.push_back({at(way.open), std::max(corner, last_corner), std::min(corner, last_corner), close, 1, first});
        for (int later : {1, 2}) bars.push_back({close, close, close, close, 1, first + later * step});
        if (day) bars.push_back({close, close, close, close, 1, first + 24 * step});

        Late host;
        host.sent = sent;
        host.order = tx(side * way.units);
        if (way.stop) host.order.trigger = no::Stop{at(way.level)};
        else host.order.trigger = no::Limit{at(way.level)};
        REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
        host.run(bars.data(), static_cast<int>(bars.size()));
        completed(host);

        const auto fills = events<no::ExecutionAppliedEvent>(host);
        REQUIRE(fills.size() == 1);
        near(fills[0].resolved_price, last_corner);
        CHECK(fills[0].interval_index() == 0);
        CHECK(fills[0].cursor.point.path_phase == NativePathPhase::Close);
        // The same page: such an order "trades first at the start of the next leg and names that
        // leg, at position 0". Red before: a way that falls began at the zero below zero, and
        // one without length at 1.
        CHECK(fills[0].cursor.t == 0 && !std::signbit(fills[0].cursor.t));
    });
}

}  // namespace

int main() {
    for (double close : {105.0, 101.0, 95.0})
        for (double units : {99.0, -99.0, 101.0, -101.0}) {
            the_close_plays_no_part("C++", in_cpp, units, close);
            the_close_plays_no_part("C", in_c, units, close);
        }
    for (int side : {1, -1}) {
        for (Sent sent : {Sent::WithThirdInput, Sent::WithSeriesBar, Sent::OnTheNextDay})
            the_last_way_begins_with_a_look(
                {"a stop that the last corner and the close have passed", 102, 99, 105, 103, 1, true, 98}, sent, side);
        the_last_way_begins_with_a_look(
            {"a limit that the last corner has reached", 100.37, 102.62, 98.6, 101.52, 1, false, 101.19},
            Sent::WithThirdInput, side);
        the_last_way_begins_with_a_look(
            {"a stop that the last corner has reached", 116, 121, 114, 119, -1.5, true, 115},
            Sent::WithThirdInput, side);
        the_last_way_begins_with_a_look(
            {"a stop that the last corner has passed, and the bar ends there", 102, 99, 105, 105, 1, true, 98},
            Sent::WithThirdInput, side);
    }
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
