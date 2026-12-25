// SPDX-License-Identifier: Apache-2.0
// What the totals of a program's report count: the closed trades, and the rows
// of what is still held when the program asks for them
// (include/pineforge/native_run_spec.hpp, report_open_position_at_end). An
// entry's fee counts with its close, or when it is paid
// (report_entry_fee_when_paid). Every row runs long and short.
#include "native_current_fixture.hpp"

#include <vector>

namespace {
using namespace r4_test;

struct Totals {
    int rows, counted;
    double net, all_net, commission, open_profit, all_loss;
    double side, other; // the fees with the longs and with the shorts, the side held first
};

// One price a bar, as points in the position's favour, counted from 100.
Totals totals(int way, const std::vector<double>& points, double fee, bool with_open_row,
              bool fee_when_paid = false) {
    Host host;
    // Bought at bars 2 and 4, sold at bar 3, each at the opening.
    host.calculation = [way](Host& h) {
        if (h.calculations == 1 || h.calculations == 3) put(h, tx(way));
        if (h.calculations == 2) put(h, flat());
    };
    auto s = spec("report-totals", fee);
    s.close_execution = NativeCloseExecution::NextEligiblePoint;
    s.report_policy = NativeReportPolicy::KernelRecorded;
    s.report_open_position_at_end = with_open_row;
    s.report_entry_fee_when_paid = fee_when_paid;
    REQUIRE(host.configure_native(s).status == NativeSetupStatus::Applied);
    std::vector<Bar> bars;
    double last = points.front();
    for (const double point : points) {
        const double open = 100 + way * last, close = 100 + way * point;
        bars.push_back({open, std::max(open, close), std::min(open, close), close, 1,
                        T + int64_t(bars.size()) * 60000});
        last = point;
    }
    host.run(bars.data(), int(bars.size()));
    completed(host);
    ReportC report{};
    host.fill_report(&report);
    const Totals out{report.total_trades, report.metrics.all.num_trades, report.net_profit,
                     report.metrics.all.net_profit, report.metrics.all.commission_paid,
                     report.metrics.equity.open_pl, report.metrics.all.gross_loss,
                     (way > 0 ? report.metrics.longs : report.metrics.shorts).commission_paid,
                     (way > 0 ? report.metrics.shorts : report.metrics.longs).commission_paid};
    BacktestEngine::free_report(&report);
    return out;
}

void expect(const Totals& got, int count, double net, double commission, double open_profit) {
    CHECK(got.rows == count && got.counted == count);
    near(got.net, net);
    near(got.all_net, net);
    near(got.commission, commission);
    // A program holds units of one side, so every fee is on that side, paid or still open.
    near(got.side, commission);
    near(got.other, 0);
    near(got.open_profit, open_profit);
}

// Bar 2 rises by 3 and the first unit is sold there at bar 3's open; bar 4
// opens at 3 and closes at 8. One trade won 3, one unit is 5 up at the end.
const std::vector<double> rise{0, 3, 3, 8};

// Won 3 - 2 fees of 1; the row of the held unit shows 5 - 2 fees: 1 + 3.
void a_held_unit_with_its_row() {
    for (const int way : {1, -1}) expect(totals(way, rise, 1, true), 2, 4, 4, 5);
}

// Without the row the held unit and the fee of its entry are in no total.
void a_held_unit_without_its_row() {
    for (const int way : {1, -1}) expect(totals(way, rise, 1, false), 1, 1, 2, 5);
}

// The same run without a fee: 3 + 5.
void a_held_unit_without_a_fee() {
    for (const int way : {1, -1}) expect(totals(way, rise, 0, true), 2, 8, 0, 5);
}

// Nothing is closed and no row is asked for: every total is zero.
void nothing_closed() {
    for (const int way : {1, -1}) expect(totals(way, {0, 5}, 1, false), 0, 0, 0, 5);
}

// Counted when it is paid, the held unit's fee of 1 is a loss without a trade:
// 1 - 1. Its row brings the fee itself, so with the row nothing changes: 1 + 3.
void a_paid_fee_counts_once() {
    for (const int way : {1, -1}) {
        const auto without = totals(way, rise, 1, false, true);
        expect(without, 1, 0, 3, 5);
        near(without.all_loss, 1);
        const auto with = totals(way, rise, 1, true, true);
        expect(with, 2, 4, 4, 5);
        near(with.all_loss, 0);
    }
}
} // namespace

int main() {
    test("a held unit with its row", a_held_unit_with_its_row);
    test("a held unit without its row", a_held_unit_without_its_row);
    test("a held unit without a fee", a_held_unit_without_a_fee);
    test("nothing closed", nothing_closed);
    test("a paid fee counts once", a_paid_fee_counts_once);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
