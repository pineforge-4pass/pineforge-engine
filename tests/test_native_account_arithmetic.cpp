// How an account reckons is a value of the run (NativeRunSpec::ten_digit_money). Where the
// run doesn't ask for ten digits, no money is rounded, and a size reads as the double next
// to its decimal. Source: docs/pages/native-engine.md, "How the account reckons". The
// numbers without rounding are those that 1.16.0 booked for the same orders.
#include "native_current_fixture.hpp"

#include <vector>

using namespace r4_test;

namespace {

NativeRunSpec account(double capital, bool ten_digits = false) {
    auto setup = spec("account-arithmetic");
    setup.initial_capital = capital;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    setup.ten_digit_money = ten_digits;
    return setup;
}

// The openings are sent on the first bar and trade on the second at the same price.
// The closes are sent there and trade on the third, at the last price.
void trade(Host& host, const NativeRunSpec& setup, double first, double last, double side,
           const std::vector<double>& opens, const std::vector<double>& closes = {}) {
    host.calculation = [&, side](Host& book) {
        if (book.calculations == 1)
            for (const double units : opens) put(book, tx(side * units));
        if (book.calculations == 2)
            for (const double units : closes) put(book, tx(-side * units, "close"));
    };
    run(host, setup, {first, first, last});
    completed(host);
}

// Writes down the profits that it is shown before a fill settles.
struct Previewed final : Host {
    mutable std::vector<double> profits;
    NativePrecommitVerdict validate_execution_precommit(const NativePrecommitView& view) const override {
        profits.insert(profits.end(), view.closed_row_pnl.begin(), view.closed_row_pnl.end());
        return NativePrecommitVerdict::Admit;
    }
};

constexpr double low = 100.1, high = 110.123456789;

// What so many units win between the two prices, and what their two fills cost together:
// without a fee, at 0.0123456789 a unit, and at a tenth of a percent.
struct Size {
    double units, gross, fees[3];
};
constexpr Size sizes[] = {
    {1e-8, 1.0023456789000008e-07, {0, 2.4691357800000001e-10, 2.10223456789e-09}},
    {.1, 1.0023456789000009, {0, .0024691357800000003, .021022345678900003}},
    {16777217.1, 168165710.64152205, {0, 414252.27030437841, 3526964.5740615223}},
};

void a_trade_keeps_every_digit() {
    struct Shape {
        std::vector<double> opens, closes;
    };
    for (const auto& size : sizes) {
        std::vector<Shape> shapes{{{size.units}, {size.units}}};
        // Three lots closed by one order, by its number, by their sum and by a turn. And
        // one lot closed by three orders. Each trade books what it would book alone.
        if (size.units == .1)
            shapes.insert(shapes.end(), {{{.1, .1, .1}, {.3}}, {{.1, .1, .1}, {.1 + .1 + .1}},
                                         {{.1, .1, .1}, {.6}}, {{.3}, {.1, .1, .1}}});
        for (const auto& shape : shapes) {
            for (const int fee : {0, 1, 2}) {
                for (const double side : {1., -1.}) {
                    auto setup = account(1e10);
                    setup.fee_kind = fee == 1 ? NativeFeeKind::CashPerUnit : NativeFeeKind::Percent;
                    setup.fee_value = fee == 0 ? 0 : fee == 1 ? .0123456789 : .1;
                    Previewed host;
                    trade(host, setup, low, high, side, shape.opens, shape.closes);
                    const auto trades = std::max(shape.opens.size(), shape.closes.size());
                    REQUIRE(host.rows().size() == trades && host.profits.size() == trades);
                    for (std::size_t i = 0; i < trades; ++i) {
                        const auto row = host.rows()[i];
                        CHECK(row.qty == size.units);
                        CHECK(row.commission == size.fees[fee]);
                        CHECK(row.pnl == side * size.gross - size.fees[fee]);
                        CHECK(host.profits[i] == row.pnl);
                    }
                    if (trades > 1) continue;
                    // The fee of the opening lies on the lot from its first moment on.
                    const auto row = host.rows()[0];
                    const double paid = row.entry_commission;
                    CHECK(row.max_runup == (side > 0 ? size.gross - paid : 0));
                    CHECK(row.max_drawdown == (side > 0 ? paid : size.gross + paid));
                    CHECK(host.native_marked_equity(high) == 1e10 + row.pnl);
                }
            }
        }
    }
}

void a_run_can_count_money_in_ten_digits() {
    // A tenth of a percent of 100.1 and of 110.123456789 is 0.1001 and, in ten digits,
    // 0.1101234568 a unit. A tenth of a unit pays 0.01001 and 0.01101234568.
    const double in = .01001, out = .01101234568;
    // The profit counts from 100.1 as 10,010 ticks of 0.01, a last digit above it. The other
    // price lies on no tick and stays as it is (the same page, "How the account reckons").
    // expectation corrected: from 100.1 -> from 10,010 ticks, because an account that counts
    // in ten digits sees the prices as a script's account does.
    const double won = (high - 10010 * .01) * .1;
    for (const double side : {1., -1.}) {
        auto setup = account(1e10, true);
        setup.fee_value = .1;
        setup.fee_kind = NativeFeeKind::Percent;
        Host host;
        trade(host, setup, low, high, side, {.1}, {.1});
        REQUIRE(host.rows().size() == 1);
        const auto row = host.rows()[0];
        CHECK(row.entry_commission == in);
        CHECK(row.commission == in + out);
        CHECK(row.pnl == side * won - in - out);
        CHECK(row.max_runup == (side > 0 ? .9923356789 : 0));
        CHECK(row.max_drawdown == (side > 0 ? in : 1.012355679));
    }
}

void a_profit_is_less_both_fees() {
    // One unit bought at 1 and sold at 2, for 0.3 an order. Both fees together are 0.6, and
    // 0.4 is left. In ten digits one fee is taken after the other.
    for (const bool ten : {false, true}) {
        for (const double side : {1., -1.}) {
            auto setup = account(100, ten);
            setup.fee_kind = NativeFeeKind::CashPerExecution;
            setup.fee_value = .3;
            Host host;
            trade(host, setup, side > 0 ? 1 : 2, side > 0 ? 2 : 1, side, {1}, {1});
            REQUIRE(host.rows().size() == 1);
            CHECK(host.rows()[0].commission == .6);
            CHECK(host.rows()[0].pnl == (ten ? .39999999999999997 : .4));
        }
    }
}

void a_whole_fee_has_the_digits_of_its_shares() {
    // Two units bought in one order and sold in two, for 1.23456789012 an order. Each sale
    // takes the whole fee of its order and half of what the lot has paid. In ten digits the
    // lot has paid 1.23456789. Otherwise every digit stays, as in 1.16.0. A lot that one
    // order closes is a row of test_native_c_api.c.
    for (const bool ten : {false, true}) {
        for (const double side : {1., -1.}) {
            auto setup = account(1000, ten);
            setup.fee_kind = NativeFeeKind::CashPerExecution;
            setup.fee_value = 1.23456789012;
            Host host;
            trade(host, setup, 1, 1, side, {2}, {1, 1});
            completed(host);
            REQUIRE(host.rows().size() == 2);
            for (std::size_t i = 0; i < 2; ++i) {
                const auto row = host.rows()[i];
                CHECK(row.entry_commission == (ten ? .617283945 : .61728394506));
                CHECK(row.exit_commission == (ten ? 1.23456789 : 1.23456789012));
            }
        }
    }
}

void a_net_profit_is_one_sum() {
    // Three trades win 0.1, lose 0.3 and win 0.2. One after the other they leave
    // 2.7755575615628914e-17. In ten digits the gains and the losses are added up apart, and
    // twice as much is left. Both are read behind the end of a run, and the next run of the
    // same host goes the other way.
    for (const bool first : {false, true}) {
        for (const double side : {1., -1.}) {
            Host host;
            host.calculation = [side](Host& book) {
                const double units[] = {.1, .3, .2};
                const int bar = book.calculations;
                if (bar > 1 && bar < 5) put(book, tx(-side * units[bar - 2], "close"));
                if (bar < 4) put(book, tx(side * units[bar - 1]));
            };
            for (const int number : {1, 2}) {
                const bool ten = number == 1 ? first : !first;
                auto setup = account(.4, ten);
                setup.identity.run_number = number;
                host.calculations = 0;
                if (side > 0) run(host, setup, {1, 1, 2, 1, 2});
                else run(host, setup, {2, 2, 1, 2, 1});
                completed(host);
                CHECK(host.rows().size() == 3);
                const double net = ten ? 5.5511151231257827e-17 : 2.7755575615628914e-17;
                CHECK(host.net() == net);
                CHECK(host.native_marked_equity(1) == (ten ? .40000000000000008 : .4));
                ReportC report{};
                host.fill_report(&report);
                CHECK(report.net_profit == net);
                CHECK(report.metrics.all.net_profit == net);
                CHECK((side > 0 ? report.metrics.longs : report.metrics.shorts).net_profit == net);
                BacktestEngine::free_report(&report);
            }
        }
    }
}

void an_open_fee_is_a_loss_or_its_lots() {
    // Three units pay one fee of 1, and two of them close one by one, 10 better. In ten
    // digits each trade takes 0.3333333333 of the fee and books the profit that it shows.
    // What is left of the fee stands among the losses, and what is held counts at its
    // average. Otherwise the lot bears its part, and its own result is added last. The unit
    // that is still held is a row of the report and brings its fees along.
    constexpr double third = .3333333333, won = 10 - third - 1;
    for (const bool ten : {false, true}) {
        for (const double side : {1., -1.}) {
            auto setup = account(1000, ten);
            setup.fee_kind = NativeFeeKind::CashPerExecution;
            setup.fee_value = 1;
            setup.report_policy = NativeReportPolicy::KernelRecorded;
            setup.report_open_position_at_end = true;
            const double last = 100 + side * 10;
            double gains = 0, fees = 1;
            Host host;
            host.calculation = [&, side](Host& book) {
                const int bar = book.calculations; // an order trades on the next one
                if (bar == 1) put(book, tx(side * 3));
                if (bar == 2 || bar == 3) put(book, tx(-side, "close"));
                if (bar < 3) return;
                gains += won;
                fees -= third;
                double equity = 1000 + (gains - fees) + (5 - bar) * 10;
                if (ten) CHECK(book.net() == gains);
                else {
                    equity = book.balance();
                    for (const auto& lot : book.native_open_lots(last)) equity += lot.unrealized_pnl;
                }
                CHECK(book.native_marked_equity(last) == equity);
            };
            run(host, setup, {100, 100, last, last});
            completed(host);
            ReportC report{};
            host.fill_report(&report);
            CHECK(report.trades_len == 3);
            double paid = 0;
            for (int i = 0; i < report.trades_len; ++i) paid += report.trades[i].commission;
            if (ten) CHECK(report.metrics.all.commission_paid == paid);
            BacktestEngine::free_report(&report);
        }
    }
}

void a_close_is_one_number() {
    // An order for 96,000,000,009 units is too large for a count in 0.00000001, so the whole
    // book counts in 0.0000001. 32,000,000,003 units are sold at 9 and bought back at 8. A count
    // that no double holds reads as the double next to its decimal, in ten digits too, and the
    // money takes that number. What the account has won is in the trade, in the balance and in
    // the equity, whether the lot closes alone or with another one.
    // expectation corrected: from 32,000,000,003.000004, the count times 0.00000001, to the size
    // as it was sent, because a double can't hold that count.
    constexpr double units = 32000000003;
    for (const double other : {0., 1.}) {
        Host host;
        host.calculation = [&](Host& book) {
            if (book.calculations == 1) {
                auto large = tx(-96000000009, "waits");
                large.trigger = no::Limit{1000};
                put(book, large);
                put(book, tx(-units));
                if (other) put(book, tx(-other));
            }
            if (book.calculations == 2) put(book, tx(units + other, "close"));
        };
        run(host, account(1000, true), {9, 9, 8});
        completed(host);
        REQUIRE(host.rows().size() == (other ? 2u : 1u));
        const auto row = host.rows()[0];
        CHECK(row.qty == units);
        CHECK(row.pnl == units);
        CHECK(host.balance() == 1000 + units + other);
        CHECK(host.native_marked_equity(8) == host.balance());
    }
}

void a_single_lot_has_its_own_average() {
    // 0.3 units bought at 7 are worth 2.1. In ten digits the average is that worth divided by
    // the size, a last bit above 7. It is the same for the lot that a close leaves.
    struct Shape {
        std::vector<double> opens, closes;
    };
    for (const auto& shape : {Shape{{.3}, {}}, Shape{{.1, .3}, {.1}}}) {
        for (const bool ten : {false, true}) {
            for (const double side : {1., -1.}) {
                auto setup = account(100, ten);
                setup.report_policy = NativeReportPolicy::KernelRecorded;
                Host host;
                trade(host, setup, 7, 8, side, shape.opens, shape.closes);
                CHECK(host.lots().size() == 1);
                CHECK(host.position_avg_price() == (ten ? 7.0000000000000009 : 7));
                ReportC report{};
                host.fill_report(&report);
                CHECK(report.metrics.equity.open_pl == side * (ten ? .29999999999999971 : .3));
                BacktestEngine::free_report(&report);
            }
        }
    }
}

// So many hundredths of a unit, as the run reads them. In ten digits a size is its count of
// 0.00000001 times that unit: 0.7 then reads 0.70000000000000007.
double hundredths(double count, bool ten_digits) {
    return ten_digits ? count * 1e6 * 1e-8 : count / 100;
}

void a_size_reads_as_it_was_sent() {
    // Every size from 0.01 to 10.00, each as a lot of its own. One order closes them all.
    std::vector<double> sent;
    for (int i = 1; i <= 1000; ++i) sent.push_back(i / 100.);
    for (const bool ten : {false, true}) {
        for (const double step : {0., .01}) {
            for (const double side : {1., -1.}) {
                auto setup = account(1e10, ten);
                if (step > 0) setup.quantity_grid = step;
                Host host;
                double fills = 0;
                host.notification = [&](Host& book, const no::ExecutionAppliedEvent& fill) {
                    const auto position = book.physical_position();
                    if (++fills > 1000) {
                        CHECK(fill.closed_units == 5005 && fill.opened_units == 0);
                        CHECK(position.signed_units == 0);
                        return;
                    }
                    const double units = hundredths(fills, ten);
                    CHECK(fill.opened_units == side * units);
                    CHECK(book.lots().back().qty == units);
                    CHECK(position.signed_units == side * hundredths(fills * (fills + 1) / 2, ten));
                    if (ten) return;
                    CHECK(fill.filled_working == units);
                    CHECK(std::get<no::Transact>(fill.request().intent).signed_units == side * units);
                };
                trade(host, setup, 1, 1, side, sent, {5005});
                CHECK(fills == 1001);
                REQUIRE(host.rows().size() == sent.size());
                ReportC report{};
                host.fill_report(&report);
                CHECK(report.trades_len == 1000);
                for (int i = 0; i < report.trades_len; ++i) {
                    CHECK(host.rows()[i].qty == hundredths(i + 1, ten));
                    CHECK(report.trades[i].qty == hundredths(i + 1, ten));
                }
                BacktestEngine::free_report(&report);
            }
        }
    }
}

void so_does_what_a_close_takes_and_leaves() {
    // One unit less 0.3 is 0.7, and so is half of 1.4. 40000000.2 is a decimal, too, with a
    // step of 0.00000001 and without one. The last size is more than a double can count in
    // 0.00000001.
    struct Cut {
        double step, held;
        no::ReductionSize size;
        double taken, left;
    };
    const Cut cuts[] = {{0, 1, no::ExplicitUnits{.3}, .3, .7},
                        {0, 1.4, no::ScopeFraction{.5}, .7, .7},
                        {0, 40000000.3, no::ExplicitUnits{.1}, .1, 40000000.2},
                        {1e-8, 40000000.3, no::ExplicitUnits{.1}, .1, 40000000.2},
                        {0, 100000000.1, no::ExplicitUnits{.1}, .1, 100000000}};
    for (const auto& cut : cuts) {
        for (const double side : {1., -1.}) {
            auto setup = account(100);
            if (cut.step > 0) setup.quantity_grid = cut.step;
            Host host;
            host.calculation = [&](Host& book) {
                if (book.calculations == 1) put(book, tx(side * cut.held));
                if (book.calculations != 2) return;
                CHECK(book.physical_position().signed_units == side * cut.held);
                put(book, no::Request{no::Reduce{cut.size}, "part", ""});
            };
            run(host, setup, {1, 1, 1});
            completed(host);
            REQUIRE(host.rows().size() == 1 && host.lots().size() == 1);
            CHECK(host.rows()[0].qty == cut.taken);
            CHECK(host.lots()[0].qty == cut.left);
            CHECK(host.native_open_lots(1)[0].signed_units == side * cut.left);
            CHECK(host.physical_position().signed_units == side * cut.left);
        }
    }
}

void so_does_what_a_group_leaves() {
    // The market order trades and takes its size from the limit order of its group. What is
    // left of that one is the difference of the two decimals, and it trades on the next bar.
    struct Sizes {
        double limit, market, left;
    };
    for (const Sizes& size : {Sizes{1, .3, .7}, Sizes{40000000.3, .1, 40000000.2}}) {
        for (const double side : {1., -1.}) {
            const auto member = [side](double units, std::int64_t cohort, no::Trigger trigger) {
                auto request = tx(side * units);
                request.trigger = trigger;
                request.group = no::Member{1, cohort, no::GroupEffect::Reduce};
                return request;
            };
            Host host;
            host.calculation = [&](Host& book) {
                if (book.calculations != 1) return;
                put(book, member(size.limit, 1, no::Limit{100 - side * 10}));
                put(book, member(size.market, 2, no::Market{}));
            };
            run(host, account(100), {100, 100, 100 - side * 10});
            completed(host);
            const auto cuts = events<no::ReservationReducedEvent>(host);
            REQUIRE(cuts.size() == 1);
            CHECK(cuts[0].before.q == size.limit);
            CHECK(cuts[0].actual_deduction == size.market);
            const auto* left = std::get_if<no::RemainingProjectionUnits>(&cuts[0].after);
            REQUIRE(left);
            CHECK(left->q == size.left);
            const auto fills = events<no::ExecutionAppliedEvent>(host);
            REQUIRE(fills.size() == 2);
            CHECK(fills[1].opened_units == side * size.left);
            CHECK(fills[1].filled_working == size.left);
            CHECK(host.physical_position().signed_units == side * size.limit);
        }
    }
}

void a_position_has_to_fit_the_money() {
    // 101.23456789 units at 100 need 10123.456789, and 10123.456789012 are there. In ten
    // digits the need is 10123.45679, more than that.
    for (const bool ten : {false, true}) {
        for (const double side : {1., -1.}) {
            auto setup = account(10123.456789012, ten);
            setup.initial_margin_fraction = 1;
            Host host;
            trade(host, setup, 100, 100, side, {101.23456789});
            const auto refused = events<no::MatchRejectedEvent>(host);
            if (ten) {
                REQUIRE(refused.size() == 1);
                CHECK(refused[0].reason == no::MatchRejectReason::InitialMargin);
                CHECK(host.physical_position().signed_units == 0);
            } else {
                CHECK(refused.empty());
                CHECK(host.physical_position().signed_units == side * 101.23456789);
            }
        }
    }
}

void a_share_of_the_equity_is_money() {
    // Half of 10123.456789012 is 5061.728394506, in ten digits 5061.728395. At 1 a unit it
    // buys as many units, cut to 0.00000001.
    for (const bool ten : {false, true}) {
        for (const double side : {1., -1.}) {
            no::Sized half;
            half.side = side > 0 ? no::Side::Long : no::Side::Short;
            half.basis = no::EquityFraction{.5};
            Host host;
            host.calculation = [&](Host& book) {
                if (book.calculations == 1) put(book, no::Request{half, "half", ""});
            };
            run(host, account(10123.456789012, ten), {1, 1});
            completed(host);
            const double units = ten ? 506'172'839'500 * 1e-8 : 5061.7283945;
            CHECK(host.physical_position().signed_units == side * units);
        }
    }
}

void a_margin_call_restores_money() {
    // Half of the position's value has to be there. 20000 units bought at 1 need 5000 at
    // 0.5, and 4691.35802746875 are left. The missing part covers 617.2839450625, that is
    // 1234.567890125 units. 10000 units sold at 1 need 10000 at 2, and 8765.432109675 are
    // left. The missing part covers 2469.13578065, that is 1234.567890325 units. In ten
    // digits the two parts cover 617.2839451 and 2469.135781.
    struct Call {
        double side, units, capital, price, every, ten;
    };
    for (const Call& call : {Call{1, 20000, 14691.35802746875, .5, 1234.56789012, 123'456'789'020 * 1e-8},
                             Call{-1, 10000, 18765.432109675, 2, 1234.56789032, 123'456'789'050 * 1e-8}}) {
        for (const bool ten : {false, true}) {
            auto setup = account(call.capital, ten);
            setup.margin = NativeMarginModel{.5, .5, .5, .5};
            Host host;
            trade(host, setup, 1, call.price, call.side, {call.units});
            REQUIRE(host.rows().size() == 1);
            CHECK(host.rows()[0].exit_price == call.price);
            CHECK(host.rows()[0].qty == (ten ? call.ten : call.every));
        }
    }
}

void the_value_belongs_to_the_run() {
    const NativeRunSpec setups[] = {account(100), account(100, true)};
    Host hosts[2];
    for (int i = 0; i < 2; ++i)
        REQUIRE(hosts[i].configure_native(setups[i]).status == NativeSetupStatus::Applied);
    CHECK(native_run_spec_digest(setups[0]) != native_run_spec_digest(setups[1]));
    CHECK(hosts[0].native_continuation_hash() != hosts[1].native_continuation_hash());
}

} // namespace

int main() {
    test("a trade keeps every digit", a_trade_keeps_every_digit);
    test("a run can count money in ten digits", a_run_can_count_money_in_ten_digits);
    test("a profit is less both fees", a_profit_is_less_both_fees);
    test("a whole fee has the digits of its shares", a_whole_fee_has_the_digits_of_its_shares);
    test("a net profit is one sum", a_net_profit_is_one_sum);
    test("an open fee is a loss or its lot's", an_open_fee_is_a_loss_or_its_lots);
    test("a close is one number", a_close_is_one_number);
    test("a single lot has its own average", a_single_lot_has_its_own_average);
    test("a size reads as it was sent", a_size_reads_as_it_was_sent);
    test("so does what a close takes and leaves", so_does_what_a_close_takes_and_leaves);
    test("so does what a group leaves", so_does_what_a_group_leaves);
    test("a position has to fit the money", a_position_has_to_fit_the_money);
    test("a share of the equity is money", a_share_of_the_equity_is_money);
    test("a margin call restores money", a_margin_call_restores_money);
    test("the value belongs to the run", the_value_belongs_to_the_run);
    return failures == 0 ? 0 : 1;
}
