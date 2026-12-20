// SPDX-License-Identifier: Apache-2.0
#include "native_terms_fixture.hpp"
#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>

namespace {
using namespace r4_test;

void count(const char* what, std::size_t actual, std::size_t expected) {
    if (actual == expected) return;
    std::cerr << "NOT COMPARED " << scenario << ' ' << what << " actual=" << actual
              << " expected=" << expected << '\n';
    ++failures;
    throw r4_test::Stop{};
}

struct Book : Host {
    void prepare_native_begin(const NativeBeginArgs&) override {
        as_native_consumer(execution_consumer()).request_core().stage_close_order(no::CloseOrder::OldestFirst);
    }
    const order_machine::Account& account() {
        const auto& link = NativeExecutionConsumer::bound(*this).orders_;
        REQUIRE(link);
        return link->account();
    }
    void cut() {
        const ex::Action action = order_action::Reduce{.3};
        const ex::Fill fill{102, "sale", "", 903, 0};
        const auto preview = inspect_native_settlement(action, fill);
        CHECK(preview.status == ex::Status::Applied && preview.resulting_lot_count == 0);
        const auto result = settle_native_execution_at(action, fill, {current_bar_.timestamp, bar_index_, {}});
        CHECK(result.status == ex::Status::Applied);
    }
    double target(double units) {
        const auto preview = inspect_native_reversal_v1(ex::ReverseTo{units}, {102, "turn", "", 903, 0});
        REQUIRE(preview.status == ex::Status::Applied);
        return preview.opened_units;
    }
};

void one_order_ticket() {
    Book host;
    host.calculation = [](Host& h) {
        if (h.calculations == 1) put(h, tx(1, "first"));
        if (h.calculations == 2) put(h, tx(1, "second"));
        if (h.calculations == 3) {
            auto trail = reduce(1, "waiting");
            trail.trigger = no::Trail{1, 130};
            put(h, trail);
            auto sale = reduce(2, "sale");
            sale.trigger = no::Limit{110};
            put(h, sale);
        }
    };
    run(host, spec("single ticket", 2), {100, 101, 101, 110});
    completed(host);
    count("trades", host.rows().size(), 2);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    count("fills", fills.size(), 3);
    CHECK(fills.back().closed_units == 2 && fills.back().current_ticket == 2);
    CHECK(host.rows()[0].exit_commission == 1 && host.rows()[1].exit_commission == 1);
    // Gross 10 + 9, less two opening tickets and a single closing ticket.
    CHECK(host.account().state().gain == 13);
    CHECK(host.net() == 13);
}

void decimal_close() {
    Book host;
    host.calculation = [&](Host& h) {
        h.seed(.1, 100, 901);
        h.seed(.2, 101, 902);
        host.cut();
    };
    run(host, spec("decimal close"), {102});
    completed(host);
    count("trades", host.rows().size(), 2);
    CHECK(host.rows()[0].qty == .1 && host.rows()[1].qty == .2);
    CHECK(host.lots().empty() && host.account().state().lots.empty());
}

void booked_basis() {
    Book host;
    auto setup = spec("booked basis");
    setup.price_tick = .1;
    host.calculation = [](Host& h) {
        h.seed(1, .3, 901);
        h.seed(1, .3, 902);
    };
    run(host, setup, {.3});
    completed(host);
    count("lots", host.lots().size(), 2);
    CHECK(host.account().average_price() == .3);
    CHECK(host.position_avg_price() == host.account().average_price());
}

void reversal_steps() {
    Book host;
    auto setup = spec("turn by steps");
    setup.quantity_grid = 1e-8;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(1, "first"));
        if (h.calculations == 2) put(h, tx(1, "second"));
        if (h.calculations == 3) {
            constexpr double units = -.30000000000000004;
            CHECK(host.target(units) == -.3);
            put(h, {no::ReverseTo{units}, "turn", ""});
        }
    };
    run(host, setup, {100, 101, 102});
    completed(host);
    count("trades", host.rows().size(), 2);
    CHECK(host.physical_position().signed_units == -.3);
}

struct Children : source::PineStrategyHost {
    std::vector<double> averages;
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_order("2", true, 1);
        if (pine_bar_index() == 1) strategy_order("1", true, 1);
        if (pine_bar_index() == 2)
            strategy_exit("guard", "", std::numeric_limits<double>::quiet_NaN(), 90);
    }
    void on_native_applied_event(const no::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        if (event.closed_units) averages.push_back(physical_position().average_price);
    }
    void gap(double price, double percent) {
        source::PineStrategyConfig config;
        config.initial_capital = 10000;
        config.process_orders_on_close = false;
        config.close_entries_rule_any = false;
        config.margin_long = config.margin_short = 0;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = percent;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        fixture_retain_all_events();
        const Bar bars[] = {{100,100,100,100,1,T}, {100,100,100,100,1,T+60000},
                            {101,101,101,101,1,T+120000}, {price,price,price,price,1,T+180000}};
        run(bars, 4, "1", "1");
        REQUIRE(last_error().empty());
        count("children", averages.size(), 2);
        count("trades", closed_trade_count(), 2);
        CHECK(closed_trade(0).entry_id == "2" && closed_trade(1).entry_id == "1");
        CHECK(live_position_size() == 0);
    }
};

void first_child_basis() {
    Children host;
    host.gap(89, 0);
    CHECK(host.averages.front() == 101);
}

void signed_exit_fee() {
    Children host;
    host.gap(-10, 1);
    const auto a = host.closed_trade(0), b = host.closed_trade(1);
    CHECK(a.exit_commission == -.10 && b.exit_commission == -.10);
    near(a.pnl, -110.90);
    near(b.pnl, -111.91);
    std::vector<double> realized;
    for (const auto& event : host.native_events(0))
        if (event.account) realized.push_back(event.account->realized_balance);
    count("account observations", realized.size(), 4);
    near(realized.back(), 9777.19);
    near(realized.back(), 10000 + a.pnl + b.pnl);
}
} // namespace

int main() {
    test("36 one order ticket", one_order_ticket);
    test("30 decimal close", decimal_close);
    test("31 booked basis", booked_basis);
    test("29 reversal steps", reversal_steps);
    test("37 first child basis", first_child_basis);
    test("38 signed exit fee", signed_exit_fee);
    return failures ? 1 : 0;
}
