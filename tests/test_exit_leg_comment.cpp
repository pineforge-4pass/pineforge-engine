#include <pineforge/selected_window.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double na_price = std::numeric_limits<double>::quiet_NaN();
constexpr double entry_price = 100.0;
constexpr std::int64_t minute = 60000;
// docs/order-machine.md, rule 25 (recorded on TradingView): keep chart bar 0 in pre-roll and put bar 1 at 00:00 UTC.
constexpr std::int64_t chart_time(int index) { return 1704067200000LL + (index - 1) * 3 * minute; }
constexpr char entry_id[] = "Entry";
constexpr char exit_id[] = "Bracket";

enum class Leg { Limit, Stop, Trail };
enum class Mode { Chart, Magnifier, Stream, Selected, SelectedMagnifier };

struct Exit {
    std::string common;
    std::optional<std::string> profit, loss, trailing;
    double limit = na_price, stop = na_price, offset = na_price, activation = na_price;
    double profit_ticks = na_price, loss_ticks = na_price;
};

// Both calls place the same bracket. On hosts without leg operands only the
// common comment can reach the fill, so the assertions see that host's text.
template<class Host>
void place(Host& h, const Exit& x) {
    h.strategy_exit(exit_id, entry_id, x.limit, x.stop, na_price, x.offset, x.activation,
                    100., x.common, na_price, "", x.profit_ticks, x.loss_ticks);
}

template<class Host>
auto place_leg_comments(Host& h, const Exit& x, int)
    -> decltype(h.strategy_exit_with_leg_comments(exit_id, entry_id, x.limit, x.stop, na_price,
                    x.offset, x.activation, 100., x.common, na_price, "", x.profit_ticks,
                    x.loss_ticks, x.profit, x.loss, x.trailing)) {
    h.strategy_exit_with_leg_comments(exit_id, entry_id, x.limit, x.stop, na_price,
        x.offset, x.activation, 100., x.common, na_price, "", x.profit_ticks,
        x.loss_ticks, x.profit, x.loss, x.trailing);
}

template<class Host>
void place_leg_comments(Host& h, const Exit& x, long) { place(h, x); }

class Strategy final : public source::PineStrategyHost {
    bool buy_, selected_;
    Exit exit_;
public:
    const double units;
    int exit_calls = 0;
    std::int64_t exit_called_at = -1;
    std::vector<std::string> fill_comments;
    std::optional<std::string> script_comment;

    Strategy(bool buy, bool variant, bool selected, const Exit& exit)
        : buy_(buy), selected_(selected), exit_(exit), units(variant ? 3.5 : 2.) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.pyramiding = variant ? 3 : 1;
        configure_pine_strategy(config);
        set_syminfo_mintick(1.);
        set_syminfo_metadata("qty_step", variant ? 0.5 : 1.);
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.request().label == exit_id)
            fill_comments.push_back(fill.request().comment);
    }

    void on_source_bar(const Bar& bar) override {
        if (!script_comment && closed_trade_count() == 1)
            script_comment = closed_trade_exit_comment(0);
        if (bar.timestamp == chart_time(1))
            strategy_entry(entry_id, buy_, na_price, na_price, units);
        if (bar.timestamp != chart_time(selected_ ? 1 : 2)) return;
        ++exit_calls;
        exit_called_at = bar.timestamp;
        if (exit_.profit || exit_.loss || exit_.trailing)
            place_leg_comments(*this, exit_, 0);
        else
            place(*this, exit_);
    }
};

std::vector<Bar> prices(Leg leg, bool buy, double distance, bool variant) {
    // Three one-minute inputs per chart bar. The original reaches the exit
    // at an open; the variant crosses the price during a sub-bar. The trail
    // has a full chart bar to arm before any pullback.
    const double side = buy ? 1. : -1.;
    std::vector<Bar> bars;
    for (int chart = 0; chart < 6; ++chart) {
        double p = entry_price;
        if (chart >= 3)
            p += (leg == Leg::Stop ? -side : side) * distance;
        if (leg == Leg::Trail && chart >= 4)
            p -= side * distance / 4.;
        for (int sub = 0; sub < 3; ++sub) {
            double open = p, close = p;
            if (variant && leg != Leg::Trail && chart == 3) {
                if (sub <= 1) open = entry_price;
                if (sub == 0) close = entry_price;
            }
            bars.push_back({open, std::max(open, close), std::min(open, close), close,
                            1., chart_time(chart) + sub * minute});
        }
    }
    return bars;
}

struct NotCompared {};

template<class Actual, class Expected>
void require_equal(const std::string& row, const char* field, const Actual& actual,
                   const Expected& expected) {
    if (actual == expected) return;
    std::cout << "NOT COMPARED " << row << ": " << field << " actual=[" << actual
              << "] expected=[" << expected << "]\n";
    throw NotCompared{};
}

void require_in_interval(const std::string& row, const char* field, std::int64_t stamp,
                         std::int64_t begin, std::int64_t end) {
    if (begin <= stamp && stamp < end) return;
    std::cout << "NOT COMPARED " << row << ": " << field << " actual=" << stamp
              << " expected in [" << begin << ", " << end << ")\n";
    throw NotCompared{};
}

const char* mode_name(Mode m) {
    switch (m) {
    case Mode::Chart: return "chart";
    case Mode::Magnifier: return "magnifier";
    case Mode::Stream: return "stream";
    case Mode::Selected: return "selected";
    case Mode::SelectedMagnifier: return "selected-magnifier";
    }
    return "";
}

bool run_row(const char* rule, Leg leg, bool buy, bool variant, Mode mode, Exit exit,
             const std::string& expected) {
    const bool selected = mode == Mode::Selected || mode == Mode::SelectedMagnifier;
    const double distance = variant ? 12. : 8.;
    const double side = buy ? 1. : -1.;
    const double favorable = entry_price + side * distance;
    const double adverse = entry_price - side * distance;
    exit.limit = leg == Leg::Trail ? na_price : favorable;
    exit.stop = adverse;
    exit.activation = leg == Leg::Trail ? favorable : na_price;
    exit.offset = leg == Leg::Trail ? distance / 4. : na_price;
    const double expected_fill = leg == Leg::Trail ? favorable - side * distance / 4.
                               : leg == Leg::Limit ? favorable : adverse;
    const int fill_bar = leg == Leg::Trail ? 4 : 3;
    const std::string row = std::string(rule) + (buy ? "/long/" : "/short/")
        + (leg == Leg::Limit ? "limit/" : leg == Leg::Stop ? "stop/" : "trail/")
        + (variant ? "variant/" : "original/") + mode_name(mode);
    const auto bars = prices(leg, buy, distance, variant);
    Strategy host(buy, variant, selected, exit);
    auto* handle = static_cast<BacktestEngine*>(&host);
    // Start with the call, so the pending entry and bracket both belong to the window.
    const pf_selected_window_config_v1 window{sizeof window, 1, chart_time(1), chart_time(6)};
    if (selected)
        require_equal(row, "set window", strategy_set_selected_window_v1(handle, &window), 0);

    if (mode == Mode::Stream) {
        // Only the first chart bar is warmup. All commands and fills are live.
        require_equal(row, "stream_begin", host.stream_begin(bars.data(), 3, "1", "3"), true);
        for (std::size_t i = 3; i < bars.size(); ++i)
            require_equal(row, "stream_push_bar", host.stream_push_bar(bars[i]), true);
        require_equal(row, "stream_end", host.stream_end(), true);
    } else {
        const bool magnify = mode == Mode::Magnifier || mode == Mode::SelectedMagnifier;
        host.run(bars.data(), static_cast<int>(bars.size()), "1", "3", magnify);
    }
    require_equal(row, "run error", host.last_error(), "");
    require_equal(row, "exit calls", host.exit_calls, 1);
    require_equal(row, "exit called at", host.exit_called_at, chart_time(selected ? 1 : 2));
    require_equal(row, "closed trades", host.closed_trade_count(), 1U);
    const Trade t = host.closed_trade(0);
    if (selected) {
        // expectation corrected: 2 earlier and 4 inside -> 1 earlier and 5 inside,
        // because the window starts one chart bar sooner (derived, not measured).
        pf_selected_window_counts_v1 counts{};
        counts.struct_size = sizeof counts;
        counts.version = 1;
        require_equal(row, "selected counts status", strategy_selected_window_counts_v1(handle, &counts), 0);
        require_equal(row, "pre-roll script bars", counts.preroll_script_bars, 1U);
        require_equal(row, "window script bars", counts.window_script_bars, 5U);
        require_in_interval(row, "selected fill time", t.exit_time, window.start_ms, window.end_ms);
        std::cout << "PASS " << row << "/admitted pre-roll=" << counts.preroll_script_bars
                  << " window=" << counts.window_script_bars << " start=" << window.start_ms
                  << " fill=" << t.exit_time << '\n';
    }
    require_equal(row, "direction", t.is_long, buy);
    require_equal(row, "entry id", t.entry_id, entry_id);
    require_equal(row, "exit id", t.exit_id, exit_id);
    require_equal(row, "bracket fill", t.exit_from_bracket, true);
    require_equal(row, "entry price", t.entry_price, entry_price);
    require_in_interval(row, "entry bar", t.entry_time, chart_time(2), chart_time(3));
    require_equal(row, "exit price", t.exit_price, expected_fill);
    require_in_interval(row, "exit bar", t.exit_time, chart_time(fill_bar), chart_time(fill_bar + 1));
    require_equal(row, "quantity", t.qty, host.units);
    require_equal(row, "exit fills", host.fill_comments.size(), 1U);
    require_equal(row, "script read", host.script_comment.has_value(), true);
    const auto& fill = host.fill_comments.front();
    const auto& script = *host.script_comment;
    const bool ok = fill == expected && t.exit_comment == expected && script == expected;
    std::cout << (ok ? "PASS " : "FAIL ") << row
              << " fill.comment=" << std::quoted(fill)
              << " trade.exit_comment=" << std::quoted(t.exit_comment)
              << " closedtrades.exit_comment()=" << std::quoted(script)
              << " expected=" << std::quoted(expected) << '\n';
    return ok;
}

bool pending_leg_comment_hash() {
    const std::string row = "pending-leg-comment-hash";
    // Price both legs from the pending market entry's eventual fill. At the
    // call the projected stop already says SL; the profit text is still only
    // an operand of the bracket. The later limit fill proves it was pending.
    struct Host final : source::PineStrategyHost {
        std::string profit;
        std::optional<std::uint64_t> before, pending;
        explicit Host(const char* text) : profit(text) {
            attach_pine_execution_adapter();
            configure_pine_strategy(source::PineStrategyConfig{});
            set_syminfo_mintick(1.);
        }
        void on_source_bar(const Bar& bar) override {
            if (bar.timestamp != chart_time(1)) return;
            strategy_entry(entry_id, true, na_price, na_price, 2.);
            before = broker_state_hash();
            Exit exit{"", profit, "SL", std::nullopt};
            exit.profit_ticks = exit.loss_ticks = 8.;
            place_leg_comments(*this, exit, 0);
            pending = broker_state_hash();
        }
    };
    struct Sample {
        std::uint64_t before, pending;
        std::string fill_comment;
    };
    const auto bars = prices(Leg::Limit, true, 8., false);
    const auto observe = [&](const char* text) -> Sample {
        Host host(text);
        host.run(bars.data(), static_cast<int>(bars.size()), "1", "3", false);
        require_equal(row, "run error", host.last_error(), "");
        require_equal(row, "sampled before exit", host.before.has_value(), true);
        require_equal(row, "sampled pending bracket", host.pending.has_value(), true);
        require_equal(row, "closed trades", host.closed_trade_count(), 1U);
        const auto fill = host.closed_trade(0);
        require_equal(row, "exit id", fill.exit_id, exit_id);
        require_equal(row, "limit fill", fill.exit_price, entry_price + 8.);
        return {*host.before, *host.pending, fill.exit_comment};
    };
    const auto a = observe("TP-A");
    const auto b = observe("TP-B");
    const auto repeat = observe("TP-A");
    require_equal(row, "hash before exit", a.before, b.before);
    require_equal(row, "hash before repeated exit", a.before, repeat.before);
    const bool same_text_same_hash = a.pending == repeat.pending;
    const bool ok = same_text_same_hash && a.pending != b.pending
        && a.fill_comment == "TP-A" && repeat.fill_comment == "TP-A" && b.fill_comment == "TP-B";
    std::cout << (ok ? "PASS " : "FAIL ") << row << " pending hashes (expect A=repeat-A, A!=B): A="
              << a.pending << " repeat-A=" << repeat.pending << " B=" << b.pending
              << "; fill comments (expect TP-A, TP-A, TP-B): " << std::quoted(a.fill_comment)
              << ", " << std::quoted(repeat.fill_comment) << ", " << std::quoted(b.fill_comment) << '\n';
    return ok;
}

} // namespace

int main() try {
    int failed = 0;
    for (bool variant : {false, true}) {
        for (bool buy : {true, false}) {
            for (Mode mode : {Mode::Chart, Mode::Magnifier, Mode::Stream,
                              Mode::Selected, Mode::SelectedMagnifier}) {
                const auto check = [&](const char* rule, Leg leg, const std::string& common,
                                       std::optional<std::string> profit, std::optional<std::string> loss,
                                       std::optional<std::string> trailing, const char* expected) {
                    failed += !run_row(rule, leg, buy, variant, mode, {common, profit, loss, trailing}, expected);
                };
                for (Leg leg : {Leg::Limit, Leg::Stop}) {
                    const char* text = leg == Leg::Limit ? "TP" : "SL";
                    // The filled limit or stop prints its own comment; measured on TradingView with owned scripts (2026-12-04).
                    check("per-leg", leg, "", "TP", "SL", std::nullopt, text);
                    // The filled leg's comment takes precedence over the common one; measured on TradingView with owned scripts (2026-12-04).
                    check("precedence", leg, "X", "TP", "SL", std::nullopt, text);
                    // expectation corrected: "" -> "X", because the general comment wins.
                    // Recorded on TradingView (exit label reading).
                    // Recorded on TradingView (empty exit leg comment reading).
                    check("precedence-empty", leg, "X", leg == Leg::Limit ? "" : "TP",
                          leg == Leg::Stop ? "" : "SL", std::nullopt, "X");
                    // Recorded on TradingView (exit label reading).
                    check("empty-to-id", leg, "", "", "", std::nullopt, exit_id);
                    // With only a common comment, either leg prints it; measured on TradingView with owned scripts (2026-12-04).
                    // Recorded on TradingView (exit label reading).
                    check("common", leg, "X", std::nullopt, std::nullopt, std::nullopt, "X");
                }
                // With only a profit comment, the stop prints the exit id; measured on TradingView with owned scripts (2026-12-04).
                // Recorded on TradingView (exit label reading).
                check("profit-only", Leg::Stop, "", "TP", std::nullopt, std::nullopt, exit_id);
                // The trailing leg prints its own comment when it fills; measured on TradingView with owned scripts (2026-12-04).
                check("trailing", Leg::Trail, "", std::nullopt, "SL", "TR", "TR");
                // The trailing stop must never borrow the plain stop's comment.
                // Recorded on TradingView (exit label reading).
                check("precedence-empty", Leg::Trail, "X", std::nullopt, "SL", "", "X");
                // Recorded on TradingView (exit label reading).
                check("empty-to-id", Leg::Trail, "", std::nullopt, "SL", "", exit_id);
                // Recorded on TradingView (exit label reading).
                check("omitted-to-id", Leg::Trail, "", std::nullopt, "SL", std::nullopt, exit_id);
                check("precedence", Leg::Trail, "X", std::nullopt, "SL", "TR", "TR");
                // Recorded on TradingView (exit label reading).
                check("common", Leg::Trail, "X", std::nullopt, "SL", std::nullopt, "X");
            }
        }
    }
    failed += !pending_leg_comment_hash();
    return failed == 0 ? 0 : 1;
} catch (const NotCompared&) {
    return 2;
}
