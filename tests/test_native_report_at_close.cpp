// SPDX-License-Identifier: Apache-2.0
// A program's run looks at its account once a bar: behind every closing
// calculation, at the bar's close, it folds the largest loss and the largest
// gain and adds one point to the equity curve (docs/pages/native-engine.md,
// "Reporting for native hosts"). With report_every_look it measures at every
// price in between as well. Every row runs long and short. Prices are made up
// and written as points in the position's favour, counted from 100.
#include "../src/native_execution_consumer.hpp"
#include "native_current_fixture.hpp"

#include <cstdint>
#include <functional>
#include <initializer_list>
#include <vector>

namespace {
using namespace r4_test;

struct Row { double open, best, worst, close; };
constexpr Row still{0, 0, 0, 0};

struct Program : Host {
    int way = 1;
    bool marks = false;
    std::function<void(Program&, int)> orders;

    Program(int side, std::function<void(Program&, int)> send, bool own_marks = false)
        : way(side), marks(own_marks), orders(std::move(send)) {
        calculation = [this](Host&) {
            orders(*this, calculations);
            if (marks) CHECK(mark_native_report_point(current_bar_.timestamp));
        };
    }
    double at(double points) const { return 100 + way * points; }
    // The run's own figures: parts of the first capital, in percent.
    double largest_loss() const { return max_drawdown_percent(); }
    double largest_gain() const { return max_runup_percent(); }
    double most_held() const { return max_contracts_held_all(); }
};

struct Report {
    ReportC c{};
    explicit Report(Program& program) { program.fill_report(&c); }
    Report(const Report&) = delete;
    ~Report() { BacktestEngine::free_report(&c); }
};

NativeRunSpec settings(double fee = 0, NativeReportPolicy policy = NativeReportPolicy::KernelRecorded) {
    auto s = spec("report-at-close", fee);
    s.report_policy = policy;
    s.close_execution = NativeCloseExecution::NextEligiblePoint;
    return s;
}

void play(Program& p, const std::vector<Row>& rows, const NativeRunSpec& s) {
    REQUIRE(p.configure_native(s).status == NativeSetupStatus::Applied);
    std::vector<Bar> bars;
    for (const Row& row : rows) {
        const double one = p.at(row.best), two = p.at(row.worst);
        bars.push_back({p.at(row.open), std::max(one, two), std::min(one, two), p.at(row.close), 1,
                        T + std::int64_t(bars.size()) * 60000});
    }
    p.run(bars.data(), int(bars.size()));
    completed(p);
}

// Points as gains on the 10,000 of capital, one a script bar.
struct Point { double equity, open_profit; };

void expect_points(const ReportC& report, const std::vector<Point>& expected,
                   std::int64_t step = 60000) {
    REQUIRE(report.equity_curve_len == std::int64_t(expected.size()));
    for (std::size_t i = 0; i < expected.size(); ++i) {
        CHECK(report.equity_curve[i].time_ms == T + std::int64_t(i) * step);
        near(report.equity_curve[i].equity, 10000 + expected[i].equity);
        near(report.equity_curve[i].open_profit, expected[i].open_profit);
    }
}

// The report's extremes from its curve alone: a new peak starts the gain anew,
// and a percent belongs to its largest amount.
struct Walk { double drop = 0, drop_percent = 0, rise = 0, rise_percent = 0; };

Walk walk(const ReportC& report) {
    double peak = report.equity_curve[0].equity, low = peak;
    Walk out;
    for (std::int64_t i = 0; i < report.equity_curve_len; ++i) {
        const double equity = report.equity_curve[i].equity;
        if (equity > peak) peak = low = equity;
        if (equity < low) low = equity;
        if (peak - equity > out.drop) {
            out.drop = peak - equity;
            out.drop_percent = out.drop / peak * 100.0;
        }
        if (equity - low > out.rise) {
            out.rise = equity - low;
            out.rise_percent = out.rise / low * 100.0;
        }
    }
    return out;
}

void expect_walk(const ReportC& report, const Walk& w) {
    const auto& e = report.metrics.equity;
    CHECK(e.max_equity_drawdown == w.drop && e.max_equity_drawdown_pct == w.drop_percent);
    CHECK(e.max_equity_runup == w.rise && e.max_equity_runup_pct == w.rise_percent);
}

void buy_ten(Program& p, int bar) {
    if (bar == 1) put(p, tx(10 * p.way));
}

// The same extremes whoever records the curve: the host, the kernel, or the
// kernel at the host's marks when the host marks every calculation. The largest
// position is ten after a fill, and at the host's marks it is what they see.
void extremes(const std::vector<Row>& rows, double loss, double gain,
              const std::function<void(Program&, int)>& orders = buy_ten, bool every_look = false,
              double held_at_marks = 10) {
    for (const int way : {1, -1}) {
        for (const auto policy : {NativeReportPolicy::HostRecorded, NativeReportPolicy::KernelRecorded,
                                  NativeReportPolicy::KernelRecordedAtHostMarks}) {
            const bool marked = policy == NativeReportPolicy::KernelRecordedAtHostMarks;
            Program p(way, orders, marked);
            auto s = settings(0, policy);
            s.report_every_look = every_look;
            play(p, rows, s);
            near(p.largest_loss(), loss);
            near(p.largest_gain(), gain);
            CHECK(p.most_held() == (marked ? held_at_marks : 10));
        }
    }
}

// Ten bought at bar 2's open; the bar goes 10 against them and comes back.
void a_loss_inside_the_bar() { extremes({still, {0, 0, -10, 0}, still}, 0, 0); }

// The same the other way: 10 with them, and back.
void a_gain_inside_the_bar() { extremes({still, {0, 10, 0, 0}, still}, 0, 0); }

// The first of the two at every look: 100 lost at the worst price, 1 percent of
// the first 10,000, and won again from there.
void every_look_sees_the_way() { extremes({still, {0, 0, -10, 0}, still}, 1, 1, buy_ten, true); }

// Ten bought at bar 2's open; 5 up, twenty are sold, and the bar ends 10 up. The
// 50 won at that sale are lost again 10 up, the bar's next price, so only a look
// right behind the fill can show the loss.
void every_look_sees_the_price_of_a_fill() {
    const auto turn = [](Program& p, int bar) {
        if (bar != 1) return;
        put(p, tx(10 * p.way));
        auto sale = tx(-20 * p.way, "sale");
        sale.trigger = no::Limit{p.at(5)};
        put(p, sale);
    };
    const std::vector<Row> rows{still, {0, 10, 0, 10}, {10, 10, 10, 10}};
    extremes(rows, 0, 0, turn);
    extremes(rows, 0.5, 0, turn, true);
}

// Ten bought at the open and stopped out 5 lower, in a bar that closes 10 lower. The notice of
// the purchase already sees that close: a point marked there has lost 100, which the run itself
// never reaches. "fold the run's extremes here" (native_host.hpp, mark_native_report_point).
void a_mark_counts_where_no_look_falls() {
    for (const int way : {1, -1}) {
        for (const bool every_look : {false, true}) {
            Program p(way, [](Program& h, int bar) {
                if (bar != 1) return;
                put(h, tx(10 * h.way));
                auto out = tx(-10 * h.way, "out");
                out.trigger = no::Stop{h.at(-5)};
                put(h, out);
            }, true);
            p.notification = [](Host& h, const no::ExecutionAppliedEvent&) {
                CHECK(h.mark_native_report_point(T + 60000));
            };
            auto s = settings(0, NativeReportPolicy::KernelRecordedAtHostMarks);
            s.report_every_look = every_look;
            play(p, {still, {0, 0, -10, -10}, {-10, -10, -10, -10}}, s);
            near(p.largest_loss(), 1);
        }
    }
}

// Closes of +10 and 0: 10,100 is a new peak, so the gain starts anew there; the
// fall of 100 is 1 percent of the first 10,000.
void a_new_peak_starts_the_gain_anew() {
    extremes({still, {0, 10, 0, 10}, {10, 10, 0, 0}, still}, 1, 0);
}

// Bought and stopped out 5 lower inside one bar: 50 of 10,000 are gone at its
// close. The largest position still counts the ten held in between, but not at
// the host's own marks: "A size held only between two marks does not count"
// (docs/pages/native-engine.md).
// expectation corrected: 10 -> 0 at the host's marks, because of that sentence.
void a_trade_inside_one_bar() {
    extremes({still, {0, 0, -10, 0}, still}, 0.5, 0, [](Program& p, int bar) {
        if (bar != 1) return;
        put(p, tx(10 * p.way));
        auto out = tx(-10 * p.way, "out");
        out.trigger = no::Stop{p.at(-5)};
        put(p, out);
    }, false, 0);
}

// Bought at the open, the bar closes 7 up: ten units have gained 70 there.
void the_point_stands_at_the_close() {
    for (const int way : {1, -1}) {
        Program p(way, buy_ten);
        play(p, {still, {0, 7, 0, 7}, {7, 9, 7, 9}, {9, 9, 9, 9}}, settings());
        expect_points(Report(p).c, {{0, 0}, {70, 70}, {90, 90}, {90, 90}});
    }
}

// Twenty held, ten sold 5 up, the bar closes 6 down: 50 won, 60 open: -10.
void a_partial_sale_inside_the_bar() {
    for (const int way : {1, -1}) {
        Program p(way, [](Program& h, int bar) {
            if (bar == 1) put(h, tx(20 * h.way));
            if (bar != 2) return;
            auto half = tx(-10 * h.way, "half");
            half.trigger = no::Limit{h.at(5)};
            put(h, half);
        });
        play(p, {still, still, {0, 5, -6, -6}, {-6, -6, -6, -6}}, settings());
        expect_points(Report(p).c, {{0, 0}, {0, 0}, {-10, -60}, {-10, -60}});
    }
}

// An entry's fee is booked with its close: 10,000 right behind a purchase with
// a fee of 10, and 20 less behind the sale, which pays 10 as well. Where the run
// counts it when it is paid, 9,990 stands behind the purchase.
void an_entry_fee_waits_for_its_close() {
    for (const int way : {1, -1}) {
        for (const bool when_paid : {false, true}) {
            Program p(way, [](Program& h, int bar) {
                if (bar == 1) put(h, tx(10 * h.way));
                if (bar == 2) put(h, flat());
            });
            auto s = settings(10);
            s.report_entry_fee_when_paid = when_paid;
            play(p, {still, still, still, still}, s);
            expect_points(Report(p).c, {{0, 0}, {when_paid ? -10.0 : 0.0, 0}, {-20, 0}, {-20, 0}});
            near(p.largest_loss(), 0.2);
            near(p.largest_gain(), 0);
        }
    }
}

// Three one-minute bars make a script bar. The ways inside it don't count: ten
// against, nine with, then 7 up at its close. One point a script bar.
void smaller_bars() {
    for (const int way : {1, -1}) {
        Program p(way, buy_ten);
        auto s = settings();
        s.script_tf = "3";
        play(p, {still, still, still, {0, 0, -10, -10}, {-10, 9, -10, 9}, {9, 9, 7, 7},
                 {7, 7, 7, 7}, {7, 7, 7, 7}, {7, 7, 7, 7}}, s);
        expect_points(Report(p).c, {{0, 0}, {70, 70}, {70, 70}}, 180000);
        near(p.largest_loss(), 0);
        near(p.largest_gain(), 0);
    }
}

// The same from single trades of the market: a minute that goes 10 against ten
// units and comes back, then one that ends 7 up.
void ticks() {
    for (const int way : {1, -1}) {
        Program p(way, buy_ten);
        REQUIRE(p.configure_native(settings()).status == NativeSetupStatus::Applied);
        const Bar warmup{p.at(0), p.at(0), p.at(0), p.at(0), 1, T};
        REQUIRE(p.stream_begin(&warmup, 1, "1", "1"));
        std::uint64_t sequence = 0;
        const auto print = [&](std::int64_t after, double points) {
            REQUIRE(p.stream_push_tick({T + after, ++sequence, p.at(points), 1}));
        };
        print(60000, 0);
        print(60001, -10);
        print(60002, 0);
        print(120000, 3);
        print(120001, 7);
        print(180000, 7);
        REQUIRE(p.stream_end());
        expect_points(Report(p).c, {{0, 0}, {0, 0}, {70, 70}});
        near(p.largest_loss(), 0);
        near(p.largest_gain(), 0);
    }
}

// A run that trades behind its calculation sells in the last one: that sale is
// in the last point and in the extremes. 70 won, two fees of 1: 10,068, and 2
// below the peak of 10,070.
void a_sale_in_the_last_calculation() {
    for (const int way : {1, -1}) {
        Program p(way, [](Program& h, int bar) {
            if (bar == 1) put(h, tx(10 * h.way));
            if (bar == 3) put(h, flat());
        });
        auto s = settings(1);
        s.close_execution = NativeCloseExecution::AfterCalculation;
        play(p, {still, {0, 7, 0, 7}, {7, 7, 7, 7}}, s);
        const Report report(p);
        expect_points(report.c, {{0, 0}, {70, 70}, {68, 0}});
        near(report.c.metrics.equity.max_equity_drawdown, 2);
        near(report.c.metrics.equity.max_equity_runup, 0);
        near(p.largest_loss(), 0.02);
    }
}

// The report walks from its first point, the run's own figures start at the
// first capital: ten bought before bar 1, which closes 7 down at 9,930.
void a_loss_before_the_first_point() {
    for (const int way : {1, -1}) {
        Program p(way, [](Program&, int) {});
        p.beginning = [&p](Host& h) { put(h, tx(10 * p.way)); };
        play(p, {{0, 0, -7, -7}, {-7, -7, -7, -7}}, settings());
        const Report report(p);
        expect_points(report.c, {{-70, -70}, {-70, -70}});
        near(report.c.metrics.equity.max_equity_drawdown, 0);
        near(p.largest_loss(), 0.7);
    }
}

// A percent belongs to the largest amount, not to the largest percent.
void percents_of_the_largest_amounts() {
    for (const int way : {1, -1}) {
        // 12,000, 10,000, 11,000: the peak starts the gain anew, then 1,000 from
        // a low of 10,000 is 10 percent; the fall is 2,000 of 12,000.
        Program low(way, [](Program& h, int bar) { if (bar == 1) put(h, tx(100 * h.way)); });
        play(low, {still, {0, 20, 0, 20}, {20, 20, 0, 0}, {0, 10, 0, 10}}, settings());
        const Report from_low(low);
        expect_points(from_low.c, {{0, 0}, {2000, 2000}, {0, 0}, {1000, 1000}});
        near(from_low.c.metrics.equity.max_equity_runup, 1000);
        near(from_low.c.metrics.equity.max_equity_runup_pct, 10);
        near(from_low.c.metrics.equity.max_equity_drawdown, 2000);
        near(from_low.c.metrics.equity.max_equity_drawdown_pct, 100 / 6.0);
    }
    // 100, 50, 1,000, 900: the largest fall is 100 of 1,000, 10 percent, although
    // 50 of 100 was more in percent.
    Program high(1, [](Program& h, int bar) { if (bar == 1) put(h, tx(1)); });
    auto s = settings();
    s.initial_capital = 100;
    play(high, {still, {0, 0, -50, -50}, {-50, 900, -50, 900}, {900, 900, 800, 800}}, s);
    const Report from_high(high);
    near(from_high.c.metrics.equity.max_equity_drawdown, 100);
    near(from_high.c.metrics.equity.max_equity_drawdown_pct, 10);
}

// Threes bought and sold with a fee over prices that no binary fraction meets.
void a_ragged_run(Program& p, int bars, NativeRunSpec s) {
    std::vector<Row> rows;
    std::uint32_t seed = 7;
    double last = 0;
    for (int i = 0; i < bars; ++i) {
        seed = seed * 1103515245u + 12345u;
        const double close = (double((seed >> 16) % 2001) - 1000) * 0.013;
        rows.push_back({last, std::max(last, close) + 0.37, std::min(last, close) - 0.41, close});
        last = close;
    }
    play(p, rows, s);
}

void trade_threes(Program& p, int bar) {
    if (bar % 7 == 2) put(p, tx((bar % 14 < 7 ? 3 : -3) * p.way));
    if (bar % 7 == 5) put(p, flat());
}

// A walk over the curve gives the run's extremes again, to the last bit.
void a_walk_gives_the_extremes_again() {
    for (const int way : {1, -1}) {
        Program p(way, trade_threes);
        a_ragged_run(p, 400, settings(1.3));
        const Report report(p);
        REQUIRE(report.c.equity_curve_len == 400);
        const Walk w = walk(report.c);
        CHECK(w.drop > 0 && w.rise > 0);
        expect_walk(report.c, w);
        CHECK(p.largest_loss() == w.drop / 10000 * 100.0);
        CHECK(p.largest_gain() == w.rise / 10000 * 100.0);
    }
}

// 120,000 points with 64 KiB of rows in memory: the extremes are folded along
// the way, with the curve in the report and without it.
void a_long_run_keeps_its_memory() {
    constexpr int bars = 120000;
    Walk whole;
    for (const auto mode : {ReportMode::FULL, ReportMode::SUMMARY_ONLY}) {
        Program p(1, trade_threes);
        NativeExecutionConsumer::set_row_store_bytes(p, 64 * 1024);
        REQUIRE(p.set_report_mode_v1(mode) == PF_REPORT_MODE_ACCEPTED);
        REQUIRE(p.set_equity_report_mode(mode) == 0);
        auto s = settings(1.3);
        s.event_retention = NativeEventRetention::Window;
        a_ragged_run(p, bars, s);
        CHECK(NativeExecutionConsumer::bound(p).row_capacity_within_limit(p));
        const Report report(p);
        REQUIRE(report.c.equity_curve_len == (mode == ReportMode::FULL ? bars : 0));
        if (mode == ReportMode::FULL) whole = walk(report.c);
        CHECK(whole.drop > 0 && whole.rise > 0);
        expect_walk(report.c, whole);
    }
}
} // namespace

int main() {
    test("a loss inside the bar", a_loss_inside_the_bar);
    test("a gain inside the bar", a_gain_inside_the_bar);
    test("every look sees the way", every_look_sees_the_way);
    test("every look sees the price of a fill", every_look_sees_the_price_of_a_fill);
    test("a mark counts where no look falls", a_mark_counts_where_no_look_falls);
    test("a new peak starts the gain anew", a_new_peak_starts_the_gain_anew);
    test("a trade inside one bar", a_trade_inside_one_bar);
    test("the point stands at the close", the_point_stands_at_the_close);
    test("a partial sale inside the bar", a_partial_sale_inside_the_bar);
    test("an entry fee waits for its close", an_entry_fee_waits_for_its_close);
    test("smaller bars", smaller_bars);
    test("ticks", ticks);
    test("a sale in the last calculation", a_sale_in_the_last_calculation);
    test("a loss before the first point", a_loss_before_the_first_point);
    test("percents of the largest amounts", percents_of_the_largest_amounts);
    test("a walk gives the extremes again", a_walk_gives_the_extremes_again);
    test("a long run keeps its memory", a_long_run_keeps_its_memory);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
