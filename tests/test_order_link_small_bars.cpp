#include <pineforge/run_failure.hpp>
#include <pineforge/source/order_link.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

namespace {
using namespace pineforge;
using source::OrderLink;
using ChartBar = OrderLink::ChartBar;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
int failures = 0;

template<class Expected, class Got>
void check(const char* what, const Expected& expected, const Got& got) {
    if (expected == got) return;
    ++failures;
    std::cerr << what << ": expected " << expected << ", got " << got << '\n';
}

struct Strategy final : source::PineStrategyHost {
    OrderLink link{*this};

    explicit Strategy(double capital = 10'000, double margin = 100) {
        syminfo_.tickerid = "paper:spindle";
        syminfo_.mintick = syminfo_mintick_ = 1;
        syminfo_.qty_step = qty_step_ = 1;
        config_.initial_capital = initial_capital_ = capital;
        config_.margin_long = margin;
        reset_run_state();
    }

    void begin(bool magnifier, bool after_fills = false, bool on_close = false) {
        NativeBeginArgs args{};
        args.bar_magnifier = magnifier;
        scheduler_.capture_begin(args);
        config_.calc_on_order_fills = after_fills;
        config_.process_orders_on_close = on_close;
        link.begin();
    }

    void on_source_bar(const Bar&) override {
        throw std::logic_error("unexpected second script callback");
    }

    using PineStrategyHost::signed_position_size;

    void play(const ChartBar& day, int units_at_close, int expected_after_fills) {
        link.bar({100, 100, 100, 100, 86'400'000, 1, 0}, [&](const OrderLink::Piece&, bool) {
            link.order("waiting", true, none, none, 1, {}, {}, 0);
            // Only the first of these two prices can trade.
            link.order("above", true, none, 107, 1, {}, "pair", 1);
            link.order("below", true, 99, none, 1, {}, "pair", 1);
            link.order("third", true, none, 110, 1, {}, {}, 0);
            link.order("last", true, none, 112, 1, {}, {}, 0);
            link.order("top", false, 120, none, 1, {}, {}, 0);
        });
        int after_fills = 0, closes = 0;
        double at_close = 0;
        link.bar(day, [&](const OrderLink::Piece&, bool closing) {
            if (closing) {
                ++closes;
                at_close = signed_position_size();
            } else {
                ++after_fills;
            }
        });
        link.end();
        // The rule is recorded on TradingView; the prices here are our own.
        check("calculations before the close", expected_after_fills, after_fills);
        check("closing calculations", 1, closes);
        check("units seen at the close", units_at_close, at_close);
    }
};

void small_bars(const ChartBar& day) {
    Strategy s;
    s.begin(true);
    s.play(day, 3, 0);
    const auto lots = s.native_open_lots(day.close);
    // The rule is recorded on TradingView; the prices here are our own.
    check("no sale at the chart high", 0u, s.closed_trade_count());
    check("small bar openings", 3u, lots.size());
    if (lots.size() != 3) return;
    check("first small open", 102, lots[0].entry_price);
    check("chart date", day.time_ms, lots[0].entry_time_ms);
    check("nearer high before low", "above", lots[1].entry_label);
    check("stop inside the second bar", 107, lots[1].entry_price);
    check("stop inside the third bar", 110, lots[2].entry_price);
    check("chart number", day.index, lots[2].entry_bar_index);
}

void small_close_and_gap() {
    Strategy s;
    s.begin(true);
    s.link.bar({100, 100, 100, 100, 86'400'000, 0, 0}, [&](const OrderLink::Piece&, bool) {
        // The sell stop only starts working when the buy reaches the high.
        s.link.order("first", true, none, 108, 1, {}, {}, 0);
        OrderLink::Exit exit{};
        exit.id = "out";
        exit.from_entry = "first";
        exit.percent = 100;
        exit.stop = 106;
        exit.qty = exit.limit = exit.profit = exit.loss = none;
        exit.trail_price = exit.trail_points = exit.trail_offset = none;
        s.link.exit(exit);
        s.link.order("gap buy", true, none, 113, 1, {}, {}, 0);
        s.link.order("gap sale", false, 114, none, 1, {}, {}, 0);
    });
    const ChartBar day{100, 117, 98, 114, 172'800'000, 1, 1,
                       {{100, 108, 98, 105}, {115, 117, 112, 114}}};
    s.link.bar(day, [](const OrderLink::Piece&, bool) {});
    s.link.end();
    // The rule is recorded on TradingView; the prices here are our own.
    check("two closed trades", 2u, s.closed_trade_count());
    if (s.closed_trade_count() != 2) return;
    const auto first = s.closed_trade(0);
    check("entry at the high", 108, first.entry_price);
    check("stop on the way to the small close", 106, first.exit_price);
    const auto gap = s.closed_trade(1);
    check("stop buys first", "gap buy", gap.entry_id);
    check("stop at the next open", 115, gap.entry_price);
    check("limit at the next open", 115, gap.exit_price);
}

void one_piece(const ChartBar& day) {
    Strategy s;
    s.begin(false, true);
    s.play(day, 3, 3);
    const auto lots = s.native_open_lots(day.close);
    // The rule is recorded on TradingView; the prices here are our own.
    check("sale at the chart high", 1u, s.closed_trade_count());
    if (s.closed_trade_count() == 1) {
        const auto trade = s.closed_trade(0);
        check("chart open", 102, trade.entry_price);
        check("chart high", 120, trade.exit_price);
    }
    check("remaining openings", 3u, lots.size());
    if (lots.size() != 3) return;
    check("nearer low before high", "below", lots[0].entry_label);
    check("limit on the way down", 99, lots[0].entry_price);
    check("first stop on the way up", 110, lots[1].entry_price);
    check("second stop on the way up", 112, lots[2].entry_price);
}

void fill_limit_at_second_extreme(double stop, const char* where, double expected_close) {
    Strategy s;
    s.begin(true);
    s.link.bar({100, 100, 100, 100, 86'400'000, 0, 0}, [&](const OrderLink::Piece&, bool) {
        s.link.most_fills_per_day(1);
        s.link.order("buy", true, none, stop, 1, {}, {}, 0);
    });
    // Both lows come first. The chosen high triggers the only order.
    const ChartBar day{100, 114, 98, 109, 172'800'000, 1, 1,
                       {{100, 108, 98, 105}, {103, 112, 101, 109}}};
    s.link.bar(day, [](const OrderLink::Piece&, bool) {});
    s.link.end();
    // The rule is recorded on TradingView; the prices here are our own.
    check("flat after the daily limit", 0, s.signed_position_size());
    check("one limit close", 1u, s.closed_trade_count());
    if (s.closed_trade_count() != 1) return;
    const auto trade = s.closed_trade(0);
    check("buy at the second extreme", stop, trade.entry_price);
    check("daily fill limit", "Close Position (Max number of filled orders in one day)",
          trade.exit_comment);
    check(where, expected_close, trade.exit_price);
}

template<class Action>
void expect_missing(const char* reason, Action action) {
    const std::string expected = std::string("The order machine can't decide this yet: ") + reason;
    try {
        action();
    } catch (const std::runtime_error& error) {
        check(reason, expected, error.what());
        check("failure code", true,
              classify_run_failure(error).code == RunFailureCode::setting_unsupported);
        return;
    }
    check(reason, expected, "no error");
}

void margin_fill(const ChartBar& day) {
    Strategy s(555, 50);
    s.begin(true);
    s.link.bar({106, 106, 106, 106, 86'400'000, 0, 0}, [&](const OrderLink::Piece&, bool) {
        s.link.order("held", true, none, none, 10, {}, {}, 0);
    });
    // At the low of 100 the ten units need 500 and have 495.
    s.link.bar(day, [](const OrderLink::Piece&, bool) {});
    s.link.end();
    check("one margin call", 1u, s.closed_trade_count());
    if (s.closed_trade_count() == 1)
        check("one piece still settles the call", 100, s.closed_trade(0).exit_price);
}

void separate_open(ChartBar day) {
    Strategy s;
    s.begin(true);
    s.link.bar({98, 98, 98, 98, 86'400'000, 1, 0}, [&](const OrderLink::Piece&, bool) {
        s.link.order("waiting", true, none, none, 1, {}, {}, 0);
        s.link.order("next", true, none, 101, 1, {}, {}, 0);
    });
    day.open = 100;
    int calculations = 0;
    s.link.bar(day, [&](const OrderLink::Piece&, bool) { ++calculations; });
    s.link.end();
    const auto lots = s.native_open_lots(day.close);
    // The rule is recorded on TradingView; the prices here are our own.
    check("one chart calculation", 1, calculations);
    check("two openings", 2u, lots.size());
    if (lots.size() != 2) return;
    check("waiting order at chart open", 100, lots[0].entry_price);
    check("stop at first small open", 102, lots[1].entry_price);
}

void separate_close(ChartBar day) {
    Strategy s;
    s.begin(true, false, true);
    s.link.bar({100, 100, 100, 100, 86'400'000, 1, 0}, [&](const OrderLink::Piece&, bool) {
        s.link.order("stop", true, none, 112, 1, {}, {}, 0);
    });
    // Every piece stays below the stop. The final piece closes at 106.
    day.close = 114;
    int calculations = 0;
    s.link.bar(day, [&](const OrderLink::Piece&, bool closing) {
        ++calculations;
        // The rule is recorded on TradingView; the prices here are our own.
        check("chart closing calculation", true, closing);
        check("stop traded before calculation", 1, s.signed_position_size());
        s.link.close_all();
    });
    s.link.end();
    // The rule is recorded on TradingView; the prices here are our own.
    check("only the chart close calculates", 1, calculations);
    check("one closing sale", 1u, s.closed_trade_count());
    if (s.closed_trade_count() != 1) return;
    const auto trade = s.closed_trade(0);
    check("stop at the chart print", 114, trade.entry_price);
    check("order on close at the chart print", 114, trade.exit_price);
}

void straddling_open() {
    struct Host final : source::PineStrategyHost {
        int calculations = 0;

        Host() {
            configure_pine_strategy({});
            syminfo_.tickerid = "paper:spindle";
            set_syminfo_mintick(1);
        }

        void on_source_bar(const Bar&) override {
            if (++calculations != 1) return;
            link_.order("waiting", true, none, none, 1, {}, {}, 0);
            link_.order("sell", false, 108, none, 1, {}, {}, 0);
        }
    } host;

    // Only the minute before the boundary reaches the sale. Its two-minute
    // bar ends in the second chart bar and opens after that chart bar opens.
    Bar minutes[30];
    for (int i = 0; i < 30; ++i)
        minutes[i] = {100, 102, 99, 100, 1, 86'400'000 + i * 60'000};
    minutes[14].open = 112;
    minutes[14].high = 114;
    host.run(minutes, 30, "1", "15", true);
    // The rule is recorded on TradingView; the prices here are our own.
    check("magnified run", "", host.last_error());
    check("one calculation per chart bar", 2, host.calculations);
    check("straddling sale", 1u, host.closed_trade_count());
    if (host.closed_trade_count() != 1) return;
    const auto trade = host.closed_trade(0);
    check("second chart open", 100, trade.entry_price);
    check("straddling open", 112, trade.exit_price);
    check("later chart bar owns the sale", 1, trade.exit_bar_index);
}

void unsupported() {
    expect_missing("bar magnifier with calculation after fills", [] {
        Strategy s;
        s.begin(true, true);
    });
    ChartBar margin{106, 108, 100, 105, 172'800'000, 1, 1};
    margin_fill(margin);
    margin.pieces = {{106, 108, 100, 104}, {104, 107, 103, 105}};
    expect_missing("bar magnifier: margin call inside the bar", [&] { margin_fill(margin); });
}
} // namespace

int main() {
    ChartBar day{102, 120, 88, 106, 172'800'000, 2, 1};
    one_piece(day);
    day.pieces = {{102, 105, 101, 103}, {104, 109, 97, 101}, {109, 111, 104, 106}};
    small_bars(day);
    small_close_and_gap();
    fill_limit_at_second_extreme(108, "limit close at the first high", 108);
    fill_limit_at_second_extreme(112, "limit close at the last high", 112);
    separate_open(day);
    separate_close(day);
    straddling_open();
    unsupported();
    return failures ? 1 : 0;
}
