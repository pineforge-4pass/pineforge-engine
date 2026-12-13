/*
 * One strategy.exit placed in the calculation of its market strategy.entry
 * can give one level as a price and the other as a tick distance:
 *
 *     strategy.entry("E", strategy.long)
 *     strategy.exit("X", "E", profit = 1000, stop = 95)
 *
 * The tick distance can only be priced when the entry fills, so that leg
 * waits for the fill; the priced level is an order of its own from the call.
 * At the fill the waiting leg is priced from the fill price, and the priced
 * level the caller gave must still stand beside it. In Pine v6, when
 * both prices for one leg are specified, the one reached first applies.
 *
 * Every row drives the real source host over real bars and reads the trade
 * the engine closed. The expected exit of a row is computed here from that
 * row's own inputs: the caller's priced level, or the fill bar's open plus
 * or minus the tick distance. Rows marked "red-on-base" fail on a tree that
 * loses or overrides the priced level at the fill; rows marked "control"
 * hold on both trees.
 *
 * Output: four lines per row (RUN, OBSERVED, EXPECTED, PASS or FAIL) and one
 * SUMMARY line. Exit status 1 when a row failed.
 */

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <utility>
#include <vector>

using namespace pineforge;

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kTick = 0.01;
constexpr double kQty = 2.0;
constexpr std::int64_t kFirstBarMs = 400000LL * 3600000LL;
constexpr std::int64_t kBarMs = 60000LL;

int rows_run = 0;
int rows_failed = 0;

Bar bar_at(int index, double open, double high, double low, double close) {
    Bar bar{};
    bar.open = open;
    bar.high = high;
    bar.low = low;
    bar.close = close;
    bar.volume = 1000.0;
    bar.timestamp = kFirstBarMs + static_cast<std::int64_t>(index) * kBarMs;
    return bar;
}

// The entry is called on bar 0 and fills at the open of bar 1 (100). Then
// the lows reach 98 (bar 2), 95 (bar 3) and 90 (bar 4) before the highs
// reach 105 and 110 (bar 5).
std::vector<Bar> falling_then_rising() {
    return {
        bar_at(0, 100.0, 100.5, 99.5, 100.0),
        bar_at(1, 100.0, 100.5, 99.5, 100.0),
        bar_at(2, 100.0, 100.5, 97.0, 99.0),
        bar_at(3, 99.0, 99.5, 94.0, 96.0),
        bar_at(4, 96.0, 96.5, 89.0, 90.0),
        bar_at(5, 90.0, 111.0, 89.5, 110.0),
        bar_at(6, 110.0, 110.5, 109.5, 110.0),
    };
}

// The mirror: the highs reach 102 (bar 2), 105 (bar 3) and 110 (bar 4)
// before the lows reach 95 and 90 (bar 5).
std::vector<Bar> rising_then_falling() {
    return {
        bar_at(0, 100.0, 100.5, 99.5, 100.0),
        bar_at(1, 100.0, 100.5, 99.5, 100.0),
        bar_at(2, 100.0, 103.0, 99.5, 101.0),
        bar_at(3, 101.0, 106.0, 100.5, 104.0),
        bar_at(4, 104.0, 111.0, 103.5, 110.0),
        bar_at(5, 110.0, 110.5, 89.0, 90.0),
        bar_at(6, 90.0, 90.5, 89.5, 90.0),
    };
}

// One strategy.exit call: a level is a price, a tick distance, or absent.
struct ExitCall {
    double limit = kNaN;
    double stop = kNaN;
    double profit_ticks = kNaN;
    double loss_ticks = kNaN;
};

ExitCall exit_call(double limit, double stop, double profit_ticks, double loss_ticks) {
    ExitCall call;
    call.limit = limit;
    call.stop = stop;
    call.profit_ticks = profit_ticks;
    call.loss_ticks = loss_ticks;
    return call;
}

struct Script {
    bool is_long = true;
    // The exit's from_entry: the entry id, or "" for an exit that names none.
    std::string from_entry = "E";
    // Optional limit price for the entry on bar 0; NaN places a market entry.
    double entry_limit = kNaN;
    // The exit calls made right after strategy.entry, in the calculation of
    // bar 0, in order.
    std::vector<ExitCall> with_entry;
    // The exit calls made at the close of bar 1, the position open.
    std::vector<ExitCall> after_fill;
};

class MixedExitHost final : public source::PineStrategyHost {
public:
    explicit MixedExitHost(Script script) : script_(std::move(script)) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config{};
        config.initial_capital = 1000000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = kQty;
        config.pyramiding = 1;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("Etc/UTC");
        set_syminfo_mintick(kTick);
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0) {
            strategy_entry("E", script_.is_long, script_.entry_limit, kNaN, kQty);
            for (const ExitCall& call : script_.with_entry) place(call);
        } else if (bar == 1) {
            open_size_bar1_ = open_trade_size(0);
            position_bar1_ = signed_position_size();
            for (const ExitCall& call : script_.after_fill) place(call);
        }
    }

    double open_size_bar1() const { return open_size_bar1_; }
    double position_bar1() const { return position_bar1_; }
    double closed_size(int index) const { return closed_trade_size(index); }

private:
    void place(const ExitCall& call) {
        strategy_exit("X", script_.from_entry, call.limit, call.stop, kNaN, kNaN, kNaN, 100.0,
                      "", kNaN, "", call.profit_ticks, call.loss_ticks);
    }

    Script script_;
    double open_size_bar1_ = kNaN;
    double position_bar1_ = kNaN;
};

struct Outcome {
    std::string error;
    std::string entry_id;
    std::string exit_id;
    int closed = 0;     // closed trades, the range-end mark of an open one left out
    int open_rows = 0;  // range-end marks: a position the run never closed
    bool is_long = false;
    double entry_price = kNaN;
    double exit_price = kNaN;
    double quantity = kNaN;
    int entry_bar = -1;
    int exit_bar = -1;
    double closed_size = kNaN;     // strategy.closedtrades.size(0)
    double open_size_bar1 = kNaN;  // strategy.opentrades.size(0), close of bar 1
    double position_bar1 = kNaN;   // strategy.position_size, close of bar 1
};

Outcome run_script(const Script& script, const std::vector<Bar>& bars) {
    MixedExitHost host(script);
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    Outcome out;
    out.error = host.last_error();
    out.open_size_bar1 = host.open_size_bar1();
    out.position_bar1 = host.position_bar1();
    for (int index = 0; index < host.report_trade_count(); ++index) {
        const Trade trade = host.get_report_trade(index);
        if (trade.open_at_end) {
            ++out.open_rows;
            continue;
        }
        if (out.closed == 0) {
            out.entry_id = trade.entry_id;
            out.exit_id = trade.exit_id;
            out.is_long = trade.is_long;
            out.entry_price = trade.entry_price;
            out.exit_price = trade.exit_price;
            out.quantity = trade.qty;
            out.entry_bar = trade.entry_bar_index;
            out.exit_bar = trade.exit_bar_index;
            out.closed_size = host.closed_size(index);
        }
        ++out.closed;
    }
    return out;
}

bool near(double left, double right) {
    return std::isfinite(left) && std::isfinite(right) && std::fabs(left - right) <= 1e-6;
}

const char* side_name(bool is_long) { return is_long ? "long" : "short"; }

// The entry is a market order called on bar 0: it fills at bar 1's open.
double fill_price(const std::vector<Bar>& bars) { return bars[1].open; }

// One closed trade of the whole entry quantity, at `want_exit`.
void check_exit(const char* row, const char* kind, const Script& script,
                const std::vector<Bar>& bars, double want_exit, int want_exit_bar = -1,
                int want_entry_bar = 1) {
    const Outcome got = run_script(script, bars);
    const double want_entry = bars[static_cast<std::size_t>(want_entry_bar)].open;
    const bool pass = got.error.empty() && got.closed == 1 && got.open_rows == 0
        && got.entry_id == "E" && got.exit_id == "X" && got.is_long == script.is_long
        && got.entry_bar == want_entry_bar && near(got.entry_price, want_entry)
        && near(got.exit_price, want_exit) && near(got.quantity, kQty)
        && (want_exit_bar < 0 || got.exit_bar == want_exit_bar);
    ++rows_run;
    if (!pass) ++rows_failed;
    std::printf("[694-B1] ROW %s RUN kind=%s\n", row, kind);
    std::printf("[694-B1] ROW %s OBSERVED closed=%d open_rows=%d side=%s entry=%.8f exit=%.8f "
                "qty=%.8f entry_bar=%d exit_bar=%d ids=\"%s\",\"%s\" error=\"%s\"\n",
                row, got.closed, got.open_rows, side_name(got.is_long), got.entry_price,
                got.exit_price, got.quantity, got.entry_bar, got.exit_bar, got.entry_id.c_str(),
                got.exit_id.c_str(), got.error.c_str());
    std::printf("[694-B1] ROW %s EXPECTED closed=1 open_rows=0 entry_bar=%d side=%s "
                "entry=%.8f exit=%.8f qty=%.8f ids=\"E\",\"X\"",
                row, want_entry_bar, side_name(script.is_long), want_entry, want_exit, kQty);
    if (want_exit_bar >= 0) std::printf(" exit_bar=%d", want_exit_bar);
    std::printf("\n");
    std::printf("[694-B1] ROW %s %s\n", row, pass ? "PASS" : "FAIL");
}

// Behaviour 4: strategy.opentrades.size and strategy.closedtrades.size carry
// the position's sign. Read through the host's accessors on a run whose
// position is open at bar 1 and closed by the end.
void check_signed_sizes(const char* open_row, const char* closed_row, const Script& script,
                        const std::vector<Bar>& bars) {
    const Outcome got = run_script(script, bars);
    const double want = script.is_long ? kQty : -kQty;
    const bool open_pass = got.error.empty() && near(got.open_size_bar1, want)
        && near(got.position_bar1, want);
    const bool closed_pass = got.error.empty() && got.closed == 1 && near(got.closed_size, want);
    rows_run += 2;
    if (!open_pass) ++rows_failed;
    if (!closed_pass) ++rows_failed;
    std::printf("[694-B4] ROW %s RUN kind=control\n", open_row);
    std::printf("[694-B4] ROW %s OBSERVED opentrades_size=%.8f position_size=%.8f error=\"%s\"\n",
                open_row, got.open_size_bar1, got.position_bar1, got.error.c_str());
    std::printf("[694-B4] ROW %s EXPECTED opentrades_size=%.8f position_size=%.8f\n", open_row,
                want, want);
    std::printf("[694-B4] ROW %s %s\n", open_row, open_pass ? "PASS" : "FAIL");
    std::printf("[694-B4] ROW %s RUN kind=control\n", closed_row);
    std::printf("[694-B4] ROW %s OBSERVED closed=%d closedtrades_size=%.8f error=\"%s\"\n",
                closed_row, got.closed, got.closed_size, got.error.c_str());
    std::printf("[694-B4] ROW %s EXPECTED closed=1 closedtrades_size=%.8f\n", closed_row, want);
    std::printf("[694-B4] ROW %s %s\n", closed_row, closed_pass ? "PASS" : "FAIL");
}

Script script_of(bool is_long, const std::string& from_entry, std::vector<ExitCall> with_entry,
                 std::vector<ExitCall> after_fill = {}, double entry_limit = kNaN) {
    Script script;
    script.is_long = is_long;
    script.from_entry = from_entry;
    script.entry_limit = entry_limit;
    script.with_entry = std::move(with_entry);
    script.after_fill = std::move(after_fill);
    return script;
}

enum class CrossoverExit { TickTarget, PricedTarget, AfterFill };

class CrossoverExitHost final : public source::PineStrategyHost {
public:
    explicit CrossoverExitHost(CrossoverExit exit) : exit_(exit) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config{};
        config.initial_capital = 10000.0;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 10.0;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("Etc/UTC");
        set_syminfo_mintick(kTick);
        set_syminfo_metadata("qty_step", 0.00001);
        set_syminfo_metadata("chart_ema_na_warmup", 1.0);
    }

    void on_source_bar(const Bar& bar) override {
        const bool crossed = cross_.compute(fast_.compute(bar.close), slow_.compute(bar.close));
        if (exit_ == CrossoverExit::AfterFill) {
            if (crossed && signed_position_size() == 0)
                strategy_entry("Long", true, kNaN, kNaN, 1);
            if (signed_position_size() > 0) {
                const double fill = position_avg_price();
                strategy_exit("Long exit", "Long", fill + 4, fill - 2, kNaN, kNaN, kNaN, 100, "", 1);
            }
        } else if (crossed) {
            const bool priced_target = exit_ == CrossoverExit::PricedTarget;
            strategy_entry("Long", true);
            strategy_exit("Long exit", "Long", priced_target ? bar.close * 1.012 : kNaN,
                          bar.close * 0.99, kNaN, kNaN, kNaN, 100.0, "", kNaN, "",
                          priced_target ? kNaN : 50000.0, kNaN);
        }
    }

private:
    CrossoverExit exit_;
    ta::EMA fast_{9};
    ta::EMA slow_{21};
    ta::Crossover cross_;
};

// Not measured on TradingView: the bars are invented and every expected value
// is derived by hand here.
std::vector<Bar> hourly_bars() {
    constexpr std::int64_t hour = 3600000LL;
    constexpr std::int64_t first_hour = 400000LL * hour;
    std::vector<Bar> bars;
    const auto add = [&](double open, double high, double low, double close) {
        bars.push_back({open, high, low, close, 1000.0,
                        first_hour + static_cast<std::int64_t>(bars.size()) * hour});
    };
    for (int i = 0; i < 21; ++i) add(1000.0, 1000.0, 1000.0, 1000.0);
    add(1000.0, 1100.0, 1000.0, 1100.0);  // 21: fast crosses slow.
    add(1100.0, 1600.0, 1100.0, 1600.0);  // 22: both targets are reachable.
    return bars;
}

void check_crossover_exit(const std::vector<Bar>& bars, bool priced_target) {
    struct Result {
        std::string error;
        int reports = 0;
        int closed = 0;
        int witness_count = 0;
        Trade witness{};
    };
    const auto run = [&](const std::vector<Bar>& input) {
        CrossoverExitHost host(priced_target ? CrossoverExit::PricedTarget : CrossoverExit::TickTarget);
        host.run(input.data(), static_cast<int>(input.size()), "60", "60");
        Result result;
        result.error = host.last_error();
        result.reports = host.report_trade_count();
        for (int i = 0; i < result.reports; ++i) {
            const Trade trade = host.get_report_trade(i);
            if (trade.open_at_end) continue;
            ++result.closed;
            const int entry = trade.entry_bar_index;
            const int exit = trade.exit_bar_index;
            if (entry < 1 || entry >= static_cast<int>(input.size())
                || exit < entry || exit >= static_cast<int>(input.size())
                || !trade.is_long || trade.entry_id != "Long"
                || trade.exit_id != "Long exit" || !(trade.qty > 0.0)
                || !near(trade.entry_price, input[entry].open)) {
                continue;
            }
            if (entry == 22) {
                result.witness = trade;
                ++result.witness_count;
            }
        }
        return result;
    };

    const char* row = priced_target ? "crossover.priced-target" : "crossover.tick-target";
    const Result baseline = run(bars);
    const double expected_exit = priced_target ? 1113.2 : 1600.0;
    const bool baseline_pass = baseline.error.empty() && baseline.reports == 1
        && baseline.closed == 1
        && baseline.witness_count == 1 && baseline.witness.entry_bar_index == 22
        && baseline.witness.exit_bar_index == 22
        && near(baseline.witness.entry_price, 1100.0)
        && near(baseline.witness.exit_price, expected_exit);
    std::printf("ROW %s RUN kind=synthetic\n", row);
    std::printf("ROW %s OBSERVED reports=%d closed=%d witness=%d "
                "entry=%.2f exit_bar=%d exit=%.2f error=\"%s\"\n", row, baseline.reports,
                baseline.closed, baseline.witness_count,
                baseline.witness.entry_price, baseline.witness.exit_bar_index,
                baseline.witness.exit_price, baseline.error.c_str());
    std::printf("ROW %s EXPECTED reports=1 closed=1 witness=1 "
                "entry=1100.00 exit_bar=22 exit=%.2f\n", row, expected_exit);
    std::printf("ROW %s %s\n", row, baseline_pass ? "PASS" : "FAIL");
    ++rows_run;
    if (!baseline_pass) ++rows_failed;

    auto changed = bars;
    changed[22].high = 1100.0;
    changed[22].close = 1100.0;
    const Result control = run(changed);
    // Derived, not measured: the last bar stays at the entry price,
    // so neither target is reached and the one reported trade stays open.
    const bool control_pass = control.error.empty() && control.reports == 1 && control.closed == 0;
    std::printf("ROW %s CONTROL reports=%d expected=1 closed=%d expected=0 error=\"%s\"\n",
                row, control.reports, control.closed,
                control.error.c_str());
    std::printf("ROW %s CONTROL %s\n", row, control_pass ? "PASS" : "FAIL");
    if (!control_pass) ++rows_failed;
}

// #1483 follow-up: the crossover's stop and limit start after the entry bar and fill at
// the first level reached, or at a better limit open or worse stop open.
// measured on TradingView with owned scripts (2026-12-10); the bars are invented.
void check_crossover_after_fill(const std::vector<Bar>& hours) {
    const auto hour = hours[1].timestamp - hours[0].timestamp;
    const auto bar = [&](int index, double open, double high, double low, double close) {
        return Bar{open, high, low, close, 1000, hours[0].timestamp + index * hour};
    };
    const Bar quiet = bar(22, 1130, 1131, 1129, 1130);
    const auto check = [&](const char* name, Bar fill, Bar next, Bar last, int exit_bar, double price) {
        auto bars = hours;
        bars[22] = fill;
        bars.push_back(next);
        bars.push_back(last);
        CrossoverExitHost host(CrossoverExit::AfterFill);
        host.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
        ++rows_run;
        if (!host.last_error().empty() || host.trade_count() != 1 || host.report_trade_count() != 1) {
            std::printf("ROW %s NOT COMPARED: error '%s' expected ''; closed %d reports %d expected 1 each\n",
                        name, host.last_error().c_str(), host.trade_count(), host.report_trade_count());
            ++rows_failed;
            return;
        }
        const Trade t = host.get_trade(0);
        const bool pass = t.is_long && t.entry_id == "Long" && t.exit_id == "Long exit"
            && t.qty == 1 && t.entry_bar_index == 22 && t.entry_price == fill.open
            && t.exit_bar_index == exit_bar && t.exit_price == price;
        std::printf("ROW %s %s: %s/%s %.2f from %d@%.2f to %d@%.2f; expected Long/Long exit "
                    "1 from 22@%.2f to %d@%.2f\n", name, pass ? "PASS" : "FAIL",
                    t.entry_id.c_str(), t.exit_id.c_str(), t.qty, static_cast<int>(t.entry_bar_index),
                    t.entry_price, static_cast<int>(t.exit_bar_index), t.exit_price, fill.open, exit_bar, price);
        if (!pass) ++rows_failed;
    };
    const auto wait = bar(23, 1130, 1132, 1129, 1130);
    check("fill bar reaches unarmed stop", bar(22, 1130, 1131, 1126, 1127),
          bar(23, 1125, 1126, 1124, 1125), bar(24, 1125, 1125, 1125, 1125), 23, 1125);
    check("later stop touch", quiet, wait, bar(24, 1130, 1131, 1127, 1129), 24, 1128);
    check("later limit touch", quiet, wait, bar(24, 1130, 1135, 1129, 1133), 24, 1134);
    check("later open below stop", quiet, wait, bar(24, 1125, 1127, 1123, 1126), 24, 1125);
    check("later open above limit", quiet, wait, bar(24, 1136, 1138, 1135, 1137), 24, 1136);
}

// Both legs belong to the same reservation. On the path 94 -> 111 -> 85,
// the tick target must not take the unit left for the later stop.
void check_reserved_pair() {
    class Host final : public source::PineStrategyHost {
    public:
        Host() {
            attach_pine_execution_adapter();
            set_syminfo_mintick(kTick);
        }
        void on_source_bar(const Bar&) override {
            if (pine_bar_index() != 0) return;
            strategy_entry("E", true, kNaN, kNaN, 2.0);
            strategy_exit("Pair", "E", kNaN, 95.0, kNaN, kNaN, kNaN,
                          100.0, "", 1.0, "", 1000.0);
            strategy_exit("Remainder", "E", kNaN, 90.0, kNaN, kNaN, kNaN, 100.0, "", 2.0);
        }
    };
    const auto bars = std::vector<Bar>{
        bar_at(0, 100, 101, 99, 100),
        bar_at(1, 100, 101, 94, 97),
        bar_at(2, 97, 111, 96, 110),
        bar_at(3, 110, 110, 85, 90),
    };
    const char* row = "reservation.mixed-pair";
    Host host;
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    const auto closed = host.closed_trade_count();
    const bool two = closed == 2 && host.report_trade_count() == 2;
    const Trade first = closed >= 1 ? host.get_trade(0) : Trade{};
    const Trade last = closed >= 2 ? host.get_trade(1) : Trade{};
    const bool pass = two && host.last_error().empty()
        && first.exit_id == "Pair" && last.exit_id == "Remainder"
        && first.entry_bar_index == 1 && last.entry_bar_index == 1
        && first.exit_bar_index == 1 && last.exit_bar_index == 3
        && near(first.exit_price, 95.0) && near(last.exit_price, 90.0)
        && near(first.qty, 1.0) && near(last.qty, 1.0);
    ++rows_run;
    std::printf("ROW %s RUN kind=red-on-base\n", row);
    std::printf("ROW %s OBSERVED closed=%zu reports=%d %s@%.2f x%.2f bar=%d; "
                "%s@%.2f x%.2f bar=%d error=\"%s\"\n", row, host.closed_trade_count(),
                host.report_trade_count(), first.exit_id.c_str(), first.exit_price, first.qty,
                first.exit_bar_index, last.exit_id.c_str(), last.exit_price, last.qty,
                last.exit_bar_index, host.last_error().c_str());
    std::printf("ROW %s EXPECTED Pair@95 x1 bar=1; Remainder@90 x1 bar=3\n", row);
    std::printf("ROW %s %s\n", row, pass ? "PASS" : "FAIL");
    if (!pass) ++rows_failed;
}

}  // namespace

int main() {
    const auto hours = hourly_bars();
    check_crossover_exit(hours, false);
    check_crossover_exit(hours, true);
    check_crossover_after_fill(hours);
    check_reserved_pair();
    const std::vector<Bar> falling = falling_then_rising();
    const std::vector<Bar> rising = rising_then_falling();
    const double long_fill = fill_price(falling);
    const double short_fill = fill_price(rising);

    // ---- A tick distance beside a priced level of the other kind ----------
    // Long, profit in ticks, stop as a price: the stop is the caller's 95.
    check_exit("B1.long.profit-ticks+priced-stop", "red-on-base",
               script_of(true, "E", {exit_call(kNaN, 95.0, 1000.0, kNaN)}), falling, 95.0);
    // Long, limit as a price, loss in ticks: the limit is the caller's 110.
    check_exit("B1.long.priced-limit+loss-ticks", "red-on-base",
               script_of(true, "E", {exit_call(110.0, kNaN, kNaN, 500.0)}), rising, 110.0);
    // Short, profit in ticks, stop as a price: the stop is the caller's 105.
    check_exit("B1.short.profit-ticks+priced-stop", "red-on-base",
               script_of(false, "E", {exit_call(kNaN, 105.0, 1000.0, kNaN)}), rising, 105.0);
    // Short, limit as a price, loss in ticks: the limit is the caller's 90.
    check_exit("B1.short.priced-limit+loss-ticks", "red-on-base",
               script_of(false, "E", {exit_call(90.0, kNaN, kNaN, 500.0)}), falling, 90.0);

    // ---- A priced level beside a tick distance of its own kind ------------
    // expectation corrected: 95 -> 98, 105 -> 102 and 110 -> 102, because Pine v6
    // chooses the level reached first when both operands specify the same leg.
    check_exit("long.nearer-tick-stop", "control",
               script_of(true, "E", {exit_call(kNaN, 95.0, 1000.0, 200.0)}), falling, 98.0);
    check_exit("short.nearer-tick-stop", "control",
               script_of(false, "E", {exit_call(kNaN, 105.0, 1000.0, 200.0)}), rising, 102.0);
    check_exit("long.nearer-tick-limit", "control",
               script_of(true, "E", {exit_call(110.0, kNaN, 200.0, 500.0)}), rising, 102.0);
    check_exit("long.nearer-priced-stop", "red-on-base",
               script_of(true, "E", {exit_call(kNaN, 95.0, 1000.0, 800.0)}), falling, 95.0);
    check_exit("short.nearer-priced-limit", "red-on-base",
               script_of(false, "E", {exit_call(95.0, kNaN, 1000.0, 500.0)}), falling, 95.0);

    // ---- Same pair called after the entry fills, the position open --------
    // Long stop-loss: max(stop, fill - loss * mintick).
    check_exit("in-position.long.nearer-tick-stop", "red-on-base",
               script_of(true, "E", {}, {exit_call(kNaN, 95.0, kNaN, 200.0)}), falling,
               std::max(95.0, fill_price(falling) - 200.0 * kTick), 2);
    check_exit("in-position.long.nearer-priced-stop", "control",
               script_of(true, "E", {}, {exit_call(kNaN, 95.0, kNaN, 800.0)}), falling,
               std::max(95.0, fill_price(falling) - 800.0 * kTick), 3);
    // Short stop-loss: min(stop, fill + loss * mintick).
    check_exit("in-position.short.nearer-tick-stop", "red-on-base",
               script_of(false, "E", {}, {exit_call(kNaN, 105.0, kNaN, 200.0)}), rising,
               std::min(105.0, fill_price(rising) + 200.0 * kTick), 2);
    check_exit("in-position.short.nearer-priced-stop", "control",
               script_of(false, "E", {}, {exit_call(kNaN, 105.0, kNaN, 800.0)}), rising,
               std::min(105.0, fill_price(rising) + 800.0 * kTick), 3);
    // Long take-profit: min(limit, fill + profit * mintick).
    check_exit("in-position.long.nearer-tick-limit", "red-on-base",
               script_of(true, "E", {}, {exit_call(110.0, kNaN, 200.0, kNaN)}), rising,
               std::min(110.0, fill_price(rising) + 200.0 * kTick), 2);
    check_exit("in-position.long.nearer-priced-limit", "control",
               script_of(true, "E", {}, {exit_call(105.0, kNaN, 1000.0, kNaN)}), rising,
               std::min(105.0, fill_price(rising) + 1000.0 * kTick), 3);
    // Short take-profit: max(limit, fill - profit * mintick).
    check_exit("in-position.short.nearer-tick-limit", "red-on-base",
               script_of(false, "E", {}, {exit_call(95.0, kNaN, 200.0, kNaN)}), falling,
               std::max(95.0, fill_price(falling) - 200.0 * kTick), 2);
    check_exit("in-position.short.nearer-priced-limit", "control",
               script_of(false, "E", {}, {exit_call(95.0, kNaN, 1000.0, kNaN)}), falling,
               std::max(95.0, fill_price(falling) - 1000.0 * kTick), 3);

    // ---- Prearm re-arm: exit called on the market entry's own bar ---------
    // When an exit with both a price level and a loss in ticks is called on
    // its market entry's bar before the fill, TradingView takes the nearer of
    // the two at the entry fill, and exits on the fill bar itself if that bar
    // reaches the nearer level.
    check_exit("prearm-rearm.long.nearer-tick-stop", "red-on-base",
               script_of(true, "E", {exit_call(kNaN, 95.0, kNaN, 200.0)}), falling,
               std::max(95.0, fill_price(falling) - 200.0 * kTick), 2);
    auto fill_bar_dip = falling;
    fill_bar_dip[1] = bar_at(1, 100.0, 100.5, 97.0, 99.0);
    check_exit("prearm-rearm.long.nearer-tick-stop-on-fill-bar", "red-on-base",
               script_of(true, "E", {exit_call(kNaN, 80.0, kNaN, 200.0)}), fill_bar_dip,
               fill_price(fill_bar_dip) - 200.0 * kTick, 1);
    auto fill_bar_rise = rising;
    fill_bar_rise[1] = bar_at(1, 100.0, 103.0, 99.5, 101.0);
    check_exit("prearm-rearm.short.nearer-tick-stop-on-fill-bar", "red-on-base",
               script_of(false, "E", {exit_call(kNaN, 120.0, kNaN, 200.0)}), fill_bar_rise,
               fill_price(fill_bar_rise) + 200.0 * kTick, 1);
    check_exit("prearm-rearm.long.nearer-tick-limit", "red-on-base",
               script_of(true, "E", {exit_call(110.0, kNaN, 200.0, kNaN)}), rising,
               std::min(110.0, fill_price(rising) + 200.0 * kTick), 2);
    // The limit fills at 99 on bar 1. Bar 2 reaches the nearer stop.
    const std::vector<Bar> staged_limit_bars = {
        bar_at(0, 100.0, 100.5, 99.5, 100.0),
        bar_at(1,  99.0,  99.5, 98.5,  99.0),
        bar_at(2,  99.0,  99.5, 96.0,  98.0),
        bar_at(3,  98.0,  98.5, 93.0,  95.0),
        bar_at(4,  95.0,  95.5, 94.5,  95.0),
    };
    check_exit("prearm-rearm.staged-limit-parent.priced-stop-kept", "control",
               script_of(true, "E", {exit_call(kNaN, 94.0, kNaN, 200.0)}, {}, 99.0),
               // Derived, not measured: rule 12a takes 99 - 200 × 0.01 = 97 before 94 on bar 2.
               staged_limit_bars, 97.0, 2);

    // ---- Resting limit-entry parent: exit placed on a later bar -----------
    // Bar 0 places a resting limit entry; bar 1 stays away from it so the
    // entry is still waiting when the unnamed exit (priced stop beside
    // loss = 200) is placed on a later bar (so the fill-bar prearm re-arm
    // does not fire on bar 2). Bar 2 fills the entry; bar 3 crosses the
    // nearer tick stop without touching the given stop; bar 4 touches the
    // given stop.
    const std::vector<Bar> resting_long_limit_bars = {
        bar_at(0, 100.0, 100.5, 99.5, 100.0),
        bar_at(1, 100.0, 100.5, 99.5, 100.0),
        bar_at(2,  99.0,  99.5, 98.5,  99.0),
        bar_at(3,  99.0,  99.5, 96.0,  98.0),
        bar_at(4,  98.0,  98.5, 93.0,  95.0),
        bar_at(5,  95.0,  95.5, 94.5,  95.0),
    };
    check_exit("resting-limit-parent.long.nearer-tick-stop", "red-on-base",
               script_of(true, "", {}, {exit_call(kNaN, 94.0, kNaN, 200.0)}, 99.0),
               resting_long_limit_bars,
               std::max(94.0, resting_long_limit_bars[2].open - 200.0 * kTick), 3, 2);
    const std::vector<Bar> resting_short_limit_bars = {
        bar_at(0, 100.0, 100.5,  99.5, 100.0),
        bar_at(1, 100.0, 100.5,  99.5, 100.0),
        bar_at(2, 101.0, 101.5, 100.5, 101.0),
        bar_at(3, 101.0, 104.0, 100.5, 102.0),
        bar_at(4, 102.0, 107.0, 101.5, 105.0),
        bar_at(5, 105.0, 105.5, 104.5, 105.0),
    };
    check_exit("resting-limit-parent.short.nearer-tick-stop", "red-on-base",
               script_of(false, "", {}, {exit_call(kNaN, 106.0, kNaN, 200.0)}, 101.0),
               resting_short_limit_bars,
               std::min(106.0, resting_short_limit_bars[2].open + 200.0 * kTick), 3, 2);

    // ---- The call repeated or changed before the entry fills --------------
    // The second call moves the priced stop to 96: that is the stop at the fill.
    check_exit("B1.long.priced-stop-changed-before-fill", "red-on-base",
               script_of(true, "E", {exit_call(kNaN, 95.0, 1000.0, kNaN),
                                     exit_call(kNaN, 96.0, 1000.0, kNaN)}),
               falling, 96.0);
    check_exit("B1.long.call-repeated-before-fill", "red-on-base",
               script_of(true, "E", {exit_call(kNaN, 95.0, 1000.0, kNaN),
                                     exit_call(kNaN, 95.0, 1000.0, kNaN)}),
               falling, 95.0);
    check_exit("long.replaced-by-prices-before-fill", "red-on-base",
               script_of(true, "E", {exit_call(kNaN, 95.0, 1000.0, kNaN),
                                      exit_call(106.0, 96.0, kNaN, kNaN)}), rising, 106.0);
    auto gapped = rising;
    gapped[0] = bar_at(0, 90.0, 91.0, 89.0, 90.0);
    check_exit("long.tick-target-from-gapped-fill", "control",
               script_of(true, "E", {exit_call(kNaN, 85.0, 1000.0, kNaN)}), gapped,
               fill_price(gapped) + 1000.0 * kTick);

    // ---- The same shape on an exit that names no entry --------------------
    check_exit("B1.unnamed.long.profit-ticks+priced-stop", "red-on-base",
               script_of(true, "", {exit_call(kNaN, 95.0, 1000.0, kNaN)}), falling, 95.0);
    auto swept = rising;
    swept[1] = bar_at(1, 100.0, 111.0, 96.0, 104.0);
    check_exit("short.unnamed.stop-on-entry-bar", "red-on-base",
               script_of(false, "", {exit_call(kNaN, 105.0, 1000.0, kNaN)}), swept, 105.0, 1);
    swept[1] = bar_at(1, 100.0, 111.0, 94.0, 104.0);
    check_exit("long.loss-from-fill-on-entry-bar", "control",
               script_of(true, "E", {exit_call(110.0, kNaN, kNaN, 500.0)}), swept, 95.0, 1);

    // ---- Controls: shapes that already hold --------------------------------
    // Called again at the close of the fill bar, the position open: the call
    // is priced from the position at once.
    check_exit("B1.control.long.call-repeated-after-fill", "control",
               script_of(true, "E", {exit_call(kNaN, 95.0, 1000.0, kNaN)},
                         {exit_call(kNaN, 95.0, 1000.0, kNaN)}),
               falling, 95.0);
    // No stop was ever given: the lows of bars 3 and 4 close nothing, and the
    // profit distance fills from the fill price.
    check_exit("B1.control.long.profit-ticks-only", "control",
               script_of(true, "E", {exit_call(kNaN, kNaN, 1000.0, kNaN)}), falling,
               long_fill + 1000.0 * kTick);
    // The second call leaves the stop out: it replaces the first, so no stop
    // stands at the fill.
    check_exit("B1.control.long.priced-stop-withdrawn-before-fill", "control",
               script_of(true, "E", {exit_call(kNaN, 95.0, 1000.0, kNaN),
                                     exit_call(kNaN, kNaN, 1000.0, kNaN)}),
               falling, long_fill + 1000.0 * kTick);
    check_exit("B1.control.long.priced-levels-only", "control",
               script_of(true, "E", {exit_call(110.0, 95.0, kNaN, kNaN)}), falling, 95.0);
    check_exit("B1.control.short.priced-levels-only", "control",
               script_of(false, "E", {exit_call(90.0, 105.0, kNaN, kNaN)}), rising, 105.0);
    check_exit("B1.control.long.tick-distances-only", "control",
               script_of(true, "E", {exit_call(kNaN, kNaN, 1000.0, 500.0)}), falling,
               long_fill - 500.0 * kTick);
    check_exit("B1.control.short.tick-distances-only", "control",
               script_of(false, "E", {exit_call(kNaN, kNaN, 1000.0, 500.0)}), rising,
               short_fill + 500.0 * kTick);

    // ---- Behaviour 2: a market entry and, in the same calculation, an exit
    // in ticks that names no entry. It takes effect at the entry's fill.
    check_exit("B2.control.unnamed.tick-distances-only", "control",
               script_of(true, "", {exit_call(kNaN, kNaN, 1000.0, 500.0)}), falling,
               long_fill - 500.0 * kTick);
    check_exit("B2.control.unnamed.priced-levels-only", "control",
               script_of(true, "", {exit_call(110.0, 95.0, kNaN, kNaN)}), falling, 95.0);

    // ---- Behaviour 4: signed open and closed trade sizes -------------------
    check_signed_sizes("B4.control.long.opentrades-size", "B4.control.long.closedtrades-size",
                       script_of(true, "E", {exit_call(110.0, 95.0, kNaN, kNaN)}), falling);
    check_signed_sizes("B4.control.short.opentrades-size", "B4.control.short.closedtrades-size",
                       script_of(false, "E", {exit_call(90.0, 105.0, kNaN, kNaN)}), rising);

    std::printf("[694-B1] SUMMARY rows=%d passed=%d failed=%d\n", rows_run,
                rows_run - rows_failed, rows_failed);
    return rows_failed == 0 ? 0 : 1;
}
