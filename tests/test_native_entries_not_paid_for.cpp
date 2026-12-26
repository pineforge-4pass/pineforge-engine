// SPDX-License-Identifier: Apache-2.0
// An order of a program that its account can't pay is refused whole: at its fill, or with
// NativeOrderRules::money_at_call at its call. The program hears of each refusal, and the run says in one warning how
// many there were and, of the first one, its chart bar, the money that it needed and the money that was free for it.
//
// Every account has 10,000 at an initial margin of 1, so a hundred units at 100 are all that it carries. The prices
// and sizes are made up.
#include <pineforge/pineforge.h>

#include "native_current_fixture.hpp"

#include <cstdint>
#include <functional>
#include <initializer_list>
#include <string>

using namespace r4_test;

namespace {

constexpr std::int64_t minute = 60'000;

NativeRunSpec account(bool at_call, double fee = 0) {
    auto setup = spec("not-paid-for", fee);
    setup.initial_margin_fraction = 1;
    setup.order_rules.money_at_call = at_call;
    return setup;
}

// What the run says of so many orders. The first one belongs to the bar that opens at this time. `of`: how many have
// asked for their money, 0 where all of them were refused.
std::string unpaid(int orders, std::int64_t at, const std::string& needed, const std::string& available, int of = 0) {
    return "[{\"args\":{\"available\":" + available + ",\"entries\":" + std::to_string(orders)
        + ",\"hint\":\"The account can't pay for these entries, so each was refused whole: use a smaller size, more"
          " initial_capital or, if the market has one, a lower margin rate (margin_long and margin_short in a"
          " script).\",\"needed\":" + needed + ",\"of_entries\":" + std::to_string(of ? of : orders)
        + ",\"time_ms\":" + std::to_string(at) + "},\"code\":\"entries_not_paid_for\"}]";
}

void row(const NativeRunSpec& setup, std::initializer_list<double> prices, double held, const std::string& says,
         const std::function<void(Host&)>& calculation) {
    Host host;
    host.calculation = calculation;
    run(host, setup, prices);
    completed(host);
    CHECK(host.physical_position().signed_units == held);
    const char* text = strategy_get_run_warnings(static_cast<BacktestEngine*>(&host));
    CHECK(text && text == says);
}

// Each call is an order of its own. 101 units at 100 need 10,100. The fee of 5 counts at the fill alone.
void refused_at_the_fill_or_at_the_call() {
    for (const double side : {1., -1.}) {
        row(account(false, 5), {100, 100}, 0, unpaid(2, T, "10100", "9995"), [=](Host& h) { put(h, tx(101 * side)); });
        row(account(true, 5), {100, 100}, 0, unpaid(2, T, "10100", "10000"),
            [=](Host& h) { expect_placement_refusal(h, tx(101 * side)); });
        for (const bool at_call : {false, true})
            row(account(at_call), {100, 100}, 100 * side, "[]", [=](Host& h) {
                if (h.calculations == 1) put(h, tx(100 * side));
            });
    }
}

// It fits at its call at 100, and the next bar opens at 101.
void refused_above_its_highest_price() {
    auto setup = account(true);
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    row(setup, {100, 101}, 0, unpaid(1, T + minute, "10100", "10000"), [](Host& h) {
        if (h.calculations == 1) put(h, tx(100));
    });
}

// 60 units are held and take 6,000 of the money.
void beside_a_position() {
    for (const bool at_call : {false, true})
        row(account(at_call), {100, 100}, 60, unpaid(1, T + minute, "5000", "4000", 2), [=](Host& h) {
            if (h.calculations == 1) put(h, tx(60));
            else if (at_call) expect_placement_refusal(h, tx(50));
            else put(h, tx(50));
        });
}

// 20,000 buy 200 units at 100. A size that is worked out at its call has to fit there under either rule.
void a_size_worked_out_at_the_call() {
    no::Sized size;
    size.basis = no::CashValue{20000};
    size.time = no::SizeTime::AtAcceptance;
    for (const bool at_call : {false, true})
        row(account(at_call), {100}, 0, unpaid(1, T, "20000", "10000"),
            [=](Host& h) { expect_placement_refusal(h, {size, "sized", ""}); });
}

// The stop for 10 units waits on, and 200 units need 20,000 at the call.
void a_replacement() {
    row(account(true), {100}, 0, unpaid(1, T, "20000", "10000", 2), [](Host& h) {
        const auto waiting = put(h, {no::Transact{10}, "stop", "", no::Stop{110}});
        const auto answer = h.replace(waiting, {no::Transact{200}, "stop", "", no::Stop{110}});
        CHECK(answer.status == no::ReplaceStatus::ReplaceRejected);
        CHECK(answer.reason == no::RequestRejectReason::PlacementAdmission);
    });
}

// Between two inputs of a live run a call belongs to the latest bar.
void a_call_between_two_callbacks() {
    Host host;
    REQUIRE(host.configure_native(account(true)).status == NativeSetupStatus::Applied);
    const Bar history[]{{100, 100, 100, 100, 1, T}, {100, 100, 100, 100, 1, T + minute}};
    REQUIRE(host.stream_begin(history, 2, "1", "1"));
    expect_placement_refusal(host, tx(101));
    REQUIRE(host.stream_end(false));
    completed(host);
    const char* text = strategy_get_run_warnings(static_cast<BacktestEngine*>(&host));
    CHECK(text && text == unpaid(1, T + minute, "10100", "10000"));
}

// A limit of the run stops the order ahead of the question for the money, and a side that is shut stays shut whatever
// money there is.
void refused_for_another_reason() {
    auto limited = account(false);
    limited.max_abs_units = 50;
    row(limited, {100}, 0, "[]", [](Host& h) { put(h, tx(101)); });
    for (const bool at_call : {false, true}) {
        auto shut = account(at_call);
        shut.initial_margin_fraction.reset();
        shut.margin = NativeMarginModel{0, 1, 1, 1}; // none for a buy
        shut.order_rules.free_side_shut = true;
        row(shut, {100}, 0, "[]", [=](Host& h) {
            if (at_call) expect_placement_refusal(h, tx(101));
            else put(h, tx(101));
        });
    }
}

} // namespace

int main() {
    test("refused at the fill or at the call", refused_at_the_fill_or_at_the_call);
    test("refused above its highest price", refused_above_its_highest_price);
    test("beside a position", beside_a_position);
    test("a size worked out at the call", a_size_worked_out_at_the_call);
    test("a replacement", a_replacement);
    test("a call between two callbacks", a_call_between_two_callbacks);
    test("refused for another reason", refused_for_another_reason);
    return failures ? 1 : 0;
}
