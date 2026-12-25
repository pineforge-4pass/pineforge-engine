// An open lot and a closed trade of a native host carry the time of their own
// fills: "entry_time_ms / entry_bar_index its fill point"
// (include/pineforge/native_host.hpp, NativeOpenLot). A bar's open and its
// first two ways have the bar's opening time, its last way and its close the
// closing time, a smaller bar its own opening time, a tick its own. The bar's
// number says which bar it was. Every row runs long and short. Prices are made
// up and written as points in the position's favour, counted from 100.
//
// While every fill of a history bar took that bar's opening time, the close
// had minutes 0 and 1, the last way 2, the smaller bar 6 and the execution at
// the close 1.

#include <pineforge/native_host.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
namespace no = pineforge::native_order;

constexpr std::int64_t kStart = 1736121600000LL;
constexpr std::int64_t kSecond = 1000;
constexpr std::int64_t kMinute = 60 * kSecond;
int failures = 0;

struct Row {
    double open, best, worst, close;
};
const Row flat{0, 0, 0, 0};

struct Program final : NativeStrategyHost {
    int way = 1;
    int calculations = 0, ticks = 0;
    std::function<void(Program&, int)> at_close, at_tick;
    std::optional<std::int64_t> lot_time; // of the first lot seen at a calculation

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        ++calculations;
        see_lot();
        if (at_close) at_close(*this, calculations);
    }
    void on_native_tick(const Bar&, const NativeTickContext&) override {
        ++ticks;
        see_lot();
        if (at_tick) at_tick(*this, ticks);
    }
    void see_lot() {
        const auto lots = native_open_lots(at(0));
        if (!lot_time && !lots.empty()) lot_time = lots.front().entry_time_ms;
    }
    double at(double points) const { return 100 + way * points; }
    std::optional<no::RequestHandle> send(const char* label, no::OrderIntent intent,
                                          no::Trigger trigger = no::Market{}) {
        return submit({std::move(intent), label, "", std::move(trigger)}).handle;
    }
};

Bar bar_of(const Program& p, const Row& row, std::int64_t minute) {
    const double one = p.at(row.best), two = p.at(row.worst);
    return {p.at(row.open), std::max(one, two), std::min(one, two), p.at(row.close), 1,
            kStart + minute * kMinute};
}

struct Case {
    const char* name;
    std::vector<Row> rows;
    // Both times count from the first bar's open.
    std::int64_t in, out;
    int in_bar, out_bar;
    std::function<void(Program&)> set;
    bool after_calculation = false;
    std::vector<Row> smaller; // three one-minute bars in every bar
    std::vector<double> ticks; // fifteen seconds apart, behind the rows
    std::int64_t late = 0; // the first tick, behind its bar's opening
};

void play(const Case& c) {
    for (const int way : {1, -1}) {
        Program p;
        p.way = way;
        c.set(p);
        const auto fail = [&](const char* what, long long got, long long want) {
            if (got == want) return;
            ++failures;
            std::fprintf(stderr, "%s, %s: %s %lld, expected %lld\n", c.name,
                         way > 0 ? "long" : "short", what, got, want);
        };
        const std::int64_t minutes = c.smaller.empty() ? 1 : 3;
        NativeRunSpec spec;
        spec.identity = {"trade-times", 1};
        spec.input_tf = spec.script_tf = std::to_string(minutes);
        spec.tickerid = "TEST:TIMES";
        spec.timezone = "UTC";
        spec.session = "24x7";
        spec.initial_capital = 10000;
        spec.point_value = 1;
        spec.account_fx = 1;
        spec.price_tick = 0.01;
        spec.fee_kind = NativeFeeKind::CashPerExecution;
        spec.fee_value = 0;
        spec.close_execution = c.after_calculation ? NativeCloseExecution::AfterCalculation
                                                   : NativeCloseExecution::NextEligiblePoint;
        spec.report_policy = NativeReportPolicy::KernelRecorded;
        if (!c.smaller.empty()) {
            IntrabarPath::lower_tf path;
            path.tf = "1";
            for (std::size_t i = 0; i < c.smaller.size(); ++i)
                path.bars.push_back(bar_of(p, c.smaller[i], static_cast<std::int64_t>(i)));
            spec.intrabar.value = path;
        }
        fail("configured", p.configure_native(spec).status == NativeSetupStatus::Applied, 1);
        std::vector<Bar> bars;
        for (std::size_t i = 0; i < c.rows.size(); ++i)
            bars.push_back(bar_of(p, c.rows[i], static_cast<std::int64_t>(i) * minutes));
        if (c.ticks.empty()) {
            p.run(bars.data(), static_cast<int>(bars.size()));
        } else {
            bool ok = p.stream_begin(bars.data(), static_cast<int>(bars.size()),
                                     spec.input_tf, spec.script_tf);
            std::int64_t time = kStart + static_cast<std::int64_t>(bars.size()) * kMinute + c.late;
            std::uint64_t sequence = 0;
            for (const double points : c.ticks) {
                ok = ok && p.stream_push_tick({time, ++sequence, p.at(points), 1});
                time += 15 * kSecond;
            }
            fail("streamed", ok && p.stream_end(false), 1);
        }
        if (!p.last_error().empty()) {
            ++failures;
            std::fprintf(stderr, "%s: %s\n", c.name, p.last_error().c_str());
        }
        fail("trades", p.trade_count(), 1);
        if (p.trade_count() != 1) continue;
        const auto& trade = p.get_trade(0);
        fail("lot time", p.lot_time.value_or(-1) - kStart, c.in);
        fail("entry time", trade.entry_time - kStart, c.in);
        fail("exit time", trade.exit_time - kStart, c.out);
        fail("entry bar", trade.entry_bar_index, c.in_bar);
        fail("exit bar", trade.exit_bar_index, c.out_bar);
        ReportC report{};
        p.fill_report(&report);
        fail("rows", report.trades_len, 1);
        if (report.trades_len == 1) {
            fail("reported entry time", report.trades[0].entry_time - kStart, c.in);
            fail("reported exit time", report.trades[0].exit_time - kStart, c.out);
        }
        BacktestEngine::free_report(&report);
    }
}

void enter(Program& p) { p.send("entry", no::Transact{1.0 * p.way}); }
void leave(Program& p) { p.send("exit", no::Flatten{}); }
}  // namespace

int main() {
    // Bar 1 closes at minute 1, bar 2 at minute 2.
    play({"after the calculation, at the bar's close", {flat, flat, flat},
          kMinute, 2 * kMinute, 0, 1,
          [](Program& program) {
              program.at_close = [](Program& p, int bar) {
                  if (bar == 1) enter(p);
                  if (bar == 2) leave(p);
              };
          },
          true});
    // Bar 3 goes 0, -1, 4, 0. The trail starts at 3 and follows one point
    // behind the best 4, so it's hit on the way down to the close.
    play({"on the bar's last way", {flat, flat, {0, 4, -1, 0}, flat},
          kMinute, 3 * kMinute, 1, 2,
          [](Program& program) {
              program.at_close = [](Program& p, int bar) {
                  if (bar == 1) enter(p);
                  if (bar == 2) p.send("trail", no::Flatten{}, no::Trail{1, p.at(3)});
              };
          }});
    // The same bar, and a limit at 3 on the way up to 4.
    play({"on the bar's second way", {flat, flat, {0, 4, -1, 0}, flat},
          kMinute, 2 * kMinute, 1, 2,
          [](Program& program) {
              program.at_close = [](Program& p, int bar) {
                  if (bar == 1) enter(p);
                  if (bar == 2) p.send("limit", no::Flatten{}, no::Limit{p.at(3)});
              };
          }});
    // Executed in bar 2's calculation, at its close; sold at bar 4's open.
    play({"at once in a calculation", {flat, flat, flat, flat},
          2 * kMinute, 3 * kMinute, 1, 3,
          [](Program& program) {
              program.at_close = [](Program& p, int bar) {
                  if (bar == 2) {
                      NativeCurrentExecution now;
                      now.target = p.send("at once", no::Transact{1.0 * p.way}).value();
                      p.execute_current(now);
                  }
                  if (bar == 3) leave(p);
              };
          }});
    // Bar 3 holds minutes 6, 7 and 8. Only the second of them reaches the limit.
    play({"in a smaller bar", {flat, flat, {0, 4, 0, 0}, flat},
          3 * kMinute, 7 * kMinute, 1, 2,
          [](Program& program) {
              program.at_close = [](Program& p, int bar) {
                  if (bar == 1) enter(p);
                  if (bar == 2) p.send("limit", no::Flatten{}, no::Limit{p.at(3)});
              };
          },
          false,
          {flat, flat, flat, flat, flat, flat, flat, {0, 4, 0, 0}, flat, flat, flat, flat}});
    // The ticks come at minute 2 and every 15 seconds from there: in on the
    // second, out on the fourth.
    play({"on ticks", {flat, flat},
          2 * kMinute + 15 * kSecond, 2 * kMinute + 45 * kSecond, 2, 2,
          [](Program& program) {
              program.at_tick = [](Program& p, int tick) {
                  if (tick == 1) enter(p);
                  if (tick == 3) leave(p);
              };
          },
          false, {}, {0, 1, 2, 3, 3}});
    // The first tick comes a thousandth of a second into its minute. Each order
    // is executed in the hook of the tick that sends it, and has that tick's
    // time ("the real price at its timestamp", docs/pages/native-engine.md).
    play({"at once in a tick's hook", {flat, flat},
          2 * kMinute + 1, 2 * kMinute + 30 * kSecond + 1, 2, 2,
          [](Program& program) {
              program.at_tick = [](Program& p, int tick) {
                  if (tick != 1 && tick != 3) return;
                  NativeCurrentExecution now;
                  now.target = tick == 1 ? p.send("entry", no::Transact{1.0 * p.way}).value()
                                         : p.send("exit", no::Flatten{}).value();
                  p.execute_current(now);
              };
          },
          false, {}, {1, 2, 3, 3}, 1});
    if (failures) std::fprintf(stderr, "native trade times: %d failures\n", failures);
    return failures ? 1 : 0;
}
