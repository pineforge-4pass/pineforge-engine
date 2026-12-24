// calc_on_every_history_tick works on history only. The bars given at the start of a live stream are
// history: they have the four calculations and make the trades of a run over the same bars. Each live
// bar has one calculation, and a warning says so. The next run over history has the four back.
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdio>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

using namespace pineforge;

namespace {
int failures = 0;
#define CHECK(expr) do { if (!(expr)) { ++failures; \
    std::fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #expr); } } while (false)

// One bar a minute, each with four different prices.
const std::vector<Bar> bars{{100, 102, 96, 99, 10, 0},
                            {104, 106, 98, 103, 10, 60000},
                            {110, 112, 101, 108, 10, 120000},
                            {107, 109, 105, 106, 10, 180000},
                            {111, 113, 110, 112, 10, 240000},
                            {114, 116, 108, 109, 10, 300000}};

// Buys on each odd bar and closes on each even one.
struct Script final : source::PineStrategyHost {
    explicit Script(bool history_ticks) {
        source::PineStrategyConfig config;
        config.calc_on_every_history_tick = history_ticks;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_string("currency", "USD");
    }

    int calculations = 0;
    Bar seen{};

    void on_source_bar(const Bar& bar) override {
        ++calculations;
        seen = bar;
        if (pine_bar_index() % 2 == 1) strategy_entry("Long", true);
        else strategy_close("Long");
    }

    double open_price() const { return open_trade_entry_price(0); }

    // Whether the closed trades are these, each with its entry price and its exit price.
    bool trades_are(std::initializer_list<std::pair<double, double>> expected) const {
        if (trade_count() != static_cast<int>(expected.size())) return false;
        int at = 0;
        for (const auto& [entry, exit] : expected) {
            const auto trade = get_trade(at++);
            if (trade.entry_price != entry || trade.exit_price != exit) return false;
        }
        return true;
    }

    std::string warnings() { return strategy_get_run_warnings(static_cast<BacktestEngine*>(this)); }
};

void the_start_is_history() {
    Script backtest(true), live(true);
    backtest.run(bars.data(), 3, "1", "1", false);
    CHECK(live.stream_begin(bars.data(), 3, "1", "1"));
    for (const auto* script : {&backtest, &live}) {
        CHECK(script->last_error().empty());
        // The open, both extremes and the close of three bars.
        CHECK(script->calculations == 4 * 3 && script->history_tick_coverage().size() == 3);
        // Each order is sent at the open of its bar and trades there.
        CHECK(script->trades_are({{104, 110}}));
    }

    // Requests are read before the next bar's calculation, and what they find is a new bar.
    CHECK(live.is_first_tick() && live.is_last_tick() && live.history_advances_new_bar());
    // Sent on the close of bar 3 and of bar 4, filled at the open of bar 4 and of bar 5.
    CHECK(live.stream_push_bar(bars[3]) && live.stream_push_bar(bars[4]));
    CHECK(live.calculations == 4 * 3 + 2 && live.open_price() == 111);
    CHECK(live.stream_push_bar(bars[5]));
    CHECK(live.trades_are({{104, 110}, {111, 114}}));
    const auto warnings = live.warnings();
    CHECK(warnings.rfind(R"([{"args":{},"code":"PF-W1554"},)", 0) == 0);
    CHECK(warnings.find("history_tick_coverage") != std::string::npos);
    CHECK(live.stream_end(false));
}

void once_a_bar_without_the_switch() {
    Script live(false);
    CHECK(live.stream_begin(bars.data(), 3, "1", "1"));
    for (std::size_t i = 3; i < bars.size(); ++i) CHECK(live.stream_push_bar(bars[i]));
    // Each order is sent on the close of its bar and trades at the next open.
    CHECK(live.calculations == 6 && live.trades_are({{110, 107}, {111, 114}}));
    CHECK(live.warnings() == "[]");
    CHECK(live.stream_end(false));
}

// Three minutes make a bar of the chart.
void the_start_ends_inside_a_bar() {
    Script live(true);
    CHECK(live.stream_begin(bars.data(), 4, "1", "3"));
    CHECK(live.last_error().empty() && live.calculations == 4);
    CHECK(live.stream_push_bar(bars[4]) && live.stream_push_bar(bars[5]));
    // The second bar has its last minutes live, so it is a live bar with the prices of all three.
    CHECK(live.calculations == 4 + 1);
    CHECK(live.seen.open == 107 && live.seen.high == 116 && live.seen.low == 105 && live.seen.close == 109);
    CHECK(live.stream_end(false));

    // Without one of its minutes the first bar is made of the others, in a run over history and at the
    // start of a live one.
    Script whole(true);
    CHECK(whole.stream_begin(bars.data(), 6, "1", "3"));
    for (const int lost : {0, 1, 2}) {
        auto gap = bars;
        gap.erase(gap.begin() + lost);
        Script backtest(true), started(true);
        backtest.run(gap.data(), 5, "1", "3", false);
        CHECK(started.stream_begin(gap.data(), 5, "1", "3"));
        CHECK(backtest.last_error().empty() && backtest.calculations == 4 * 2);
        CHECK(started.last_error().empty() && started.calculations == whole.calculations);
    }
}

void ticks_are_back_over_history() {
    Script after_live(true), fresh(true);
    CHECK(after_live.stream_begin(bars.data(), 3, "1", "1") && after_live.stream_push_bar(bars[3]));
    CHECK(after_live.stream_end(false));
    after_live.calculations = 0;
    for (auto* script : {&after_live, &fresh}) {
        script->run(bars.data(), static_cast<int>(bars.size()), "1", "1", false);
        CHECK(script->last_error().empty() && script->calculations == 4 * 6);
        CHECK(script->trades_are({{104, 110}, {107, 111}}));
    }
}

} // namespace

int main() {
    the_start_is_history();
    once_a_bar_without_the_switch();
    the_start_ends_inside_a_bar();
    ticks_are_back_over_history();
    return failures != 0;
}
