// SPDX-License-Identifier: Apache-2.0
#include "order_link_replay.hpp"
#include "native_current_fixture.hpp"

namespace {
using namespace r4_test;
namespace replay = order_link_replay;

replay::AccountProgram account() {
    replay::AccountProgram p;
    p.config.initial_capital = 1000;
    p.config.margin_long = p.config.margin_short = 50;
    p.price_tick = p.quantity_step = 1;
    return p;
}

struct Player final : replay::AccountPlayer {
    explicit Player(const replay::AccountProgram& p) : AccountPlayer(p) {
        fixture_retain_all_events();
    }
    void next_open(double price) {
        auto& bar = source::OrderLinkTest::active(link_).bar;
        bar.index = static_cast<int>(program().bars.size());
        bar.time_ms = program().bars.back().timestamp + replay::interval;
        link_.open(price);
        link_.end();
    }
    void check_call(const char* id, const std::vector<replay::Fill>& expected) const {
        CHECK(applied_calls == replay::Words{id});
        CHECK(applied_numbers() == applied_calls);
        CHECK(fills() == expected);
        const auto& call = expected.back();
        int calls = 0;
        for (const auto& row : native_events(0)) {
            if (!row.command) continue;
            const auto* fill = std::get_if<no::ExecutionAppliedEvent>(&*row.command);
            if (!fill || fill->definition->origin != no::RequestOrigin::KernelLiquidation) continue;
            ++calls;
            CHECK(fill->request().label == id);
            CHECK(fill->interval_index() == call.bar);
            CHECK(fill->interval_open_ms() == T + call.bar * replay::interval);
            CHECK(fill->resolved_price == call.ticks && fill->filled_working == 4);
        }
        CHECK(calls == 1);
    }
};

void kernel_ticket() {
    auto p = account();
    p.bars = {replay::point(100, T), {100, 101, 95, 96, 1, T + replay::interval}};
    p.script = {{{replay::Kind::Order, "buy", "L", {}, true, 20}}, {}};
    auto s = spec("call-fill-event");
    s.input_tf = s.script_tf = "15";
    s.initial_capital = p.config.initial_capital;
    s.price_tick = p.price_tick;
    s.quantity_grid = p.quantity_step;
    s.close_execution = NativeCloseExecution::NextEligiblePoint;
    auto& m = s.margin.emplace();
    m.initial_long = m.initial_short = 0.5;
    m.maintenance_long = m.maintenance_short = 0.5;
    m.shortfall_multiple = 4;
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations == 1) put(h, tx(20, "L"));
    };
    REQUIRE(host.configure_native(s).status == NativeSetupStatus::Applied);
    host.run(p.bars.data(), static_cast<int>(p.bars.size()));
    completed(host);
    const auto applied = events<no::ExecutionAppliedEvent>(host);
    const auto calls = events<no::MarginCallReceipt>(host);
    REQUIRE(applied.size() == 2 && host.notified.size() == 2 && calls.size() == 1);
    const auto& fill = applied.back();
    CHECK(fill.definition->origin == no::RequestOrigin::KernelLiquidation);
    CHECK(fill.ordinal == host.notified.back() && fill.ordinal == calls.front().applied.ordinal);
    CHECK(fill.request().label == "Margin call 0" && fill.request().label == calls.front().call.id);
    CHECK(fill.interval_index() == 1 && fill.closed_units == 4 && fill.resolved_price == 95);
    Player player(p);
    player.play();
    player.check_call("Margin call 0", {{1, "buy", 20, 100, "mkt"}, {1, "Margin", -4, 95, "mkt"}});
}

void call_at_next_open() {
    auto p = account();
    p.before("-", "L:+20@100");
    p.bars = {replay::point(95, T)};
    p.script = {{{replay::Kind::CloseAll, "close", {}}}};
    Player player(p);
    player.play();
    player.next_open(96);
    player.check_call("Margin call 0", {{1, "close", -20, 96, "mkt"}, {1, "Margin", -4, 96, "mkt"}});
}

void cancel_then_flatten_at_next_open() {
    auto p = account();
    for (int i = 0; i < 9; ++i) p.bars.push_back(replay::point(95, T + i * replay::interval));
    p.bars.push_back({95, 110, 93, 94, 1, T + 9 * replay::interval});
    p.script.resize(10);
    replay::Call buy{replay::Kind::Order, "B", "L", {}, true, 20};
    buy.stop = 100;
    p.script[8] = {buy};
    p.script[9] = {{replay::Kind::CancelAll, {}, {}}, {replay::Kind::Order, "C", "F", {}, false, 20}};
    Player player(p);
    player.play();
    player.next_open(101);
    // expectation corrected: 0 -> 1, because cancellation spends number 0.
    // The next look finds 940 required against 880 and queues 4 behind C.
    player.check_call("Margin call 1", {{9, "B", 20, 100, "stp"}, {10, "C", -20, 101, "mkt"},
                                       {10, "Margin", -4, 101, "mkt"}});
    CHECK(player.live_position_size() == -4);
}
} // namespace

int main() {
    r4_test::test("kernel ticket", kernel_ticket);
    r4_test::test("call at next open", call_at_next_open);
    r4_test::test("cancel then flatten at next open", cancel_then_flatten_at_next_open);
    return r4_test::failures == 0 ? 0 : 1;
}
