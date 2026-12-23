#include <pineforge/source/order_link.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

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

    void begin(bool magnifier, bool after_fills = false, bool on_close = false,
               bool every_point = false) {
        NativeBeginArgs args{};
        args.bar_magnifier = magnifier;
        scheduler_.capture_begin(args);
        config_.calc_on_order_fills = after_fills;
        config_.calc_on_every_history_tick = every_point;
        config_.process_orders_on_close = on_close;
        link.begin();
    }

    void on_source_bar(const Bar&) override {
        throw std::logic_error("unexpected second script callback");
    }

    using PineStrategyHost::signed_position_size;

    void refill(const ChartBar& day, const std::vector<double>& fills,
                const std::vector<double>& calculations) {
        config_.pyramiding = 10;
        begin(true, true);
        int id = 0;
        const auto enter = [&] {
            link.entry("buy" + std::to_string(++id), true, none, none, 1, {}, {}, 0);
        };
        link.bar({36, 36, 36, 36, 86'400'000, 0, 0}, [&](const OrderLink::Piece&, bool) {
            enter();
        });
        std::size_t before_close = 0;
        int closes = 0;
        link.bar(day, [&](const OrderLink::Piece& point, bool closing) {
            if (closing) {
                ++closes;
                check("chart close", day.close, point.close);
            } else {
                if (before_close < calculations.size())
                    check("fill calculation price", calculations[before_close], point.close);
                ++before_close;
            }
            enter();
        });
        link.end();
        check("calculations before the close", calculations.size(), before_close);
        check("closing calculations", 1, closes);
        const auto lots = native_open_lots(day.close);
        check("market entries", fills.size(), lots.size());
        if (lots.size() != fills.size()) return;
        for (std::size_t i = 0; i < fills.size(); ++i)
            check("market entry price", fills[i], lots[i].entry_price);
    }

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

void refill_at_small_bars() {
    ChartBar day{40, 58, 32, 50, 172'800'000, 1, 1,
                 {{40, 43, 34, 38}, {48, 55, 46, 50}}};
    // Recorded: imr1, ily1, iks, ilu1 for the two opens; mga:7 for the smaller close.
    Strategy{}.refill(day, {40, 40, 43, 34, 48, 48, 46, 55}, {40, 43, 34, 38, 48, 46, 55});
    day.open = 37;
    day.close = 52;
    // Recorded: imr1, ily1, iks, ilu1. The separate chart open has no second round.
    // "the closing calculation, the only one here"
    // The last buy trades at 55. There is no calculation at 50 to
    // send another buy into the jump to 52.
    Strategy{}.refill(day, {37, 40, 40, 43, 34, 48, 48, 46, 55},
                           {37, 40, 43, 34, 38, 48, 46, 55});
}

// Recorded: mga:546. A fill on the return leg brings a reply at the smaller close.
void fill_before_small_close(double first_close, bool expect_add) {
    Strategy s;
    s.begin(true, true);
    s.link.bar({30, 30, 30, 30, 86'400'000, 0, 0}, [&](const OrderLink::Piece&, bool) {
        // The stop arms on the rise to 38. Its limit only fills on the way back.
        s.link.order("return", true, 36, 37, 1, {}, {}, 0);
        s.link.order("waiting", true, none, 40, 1, {}, {}, 0);
    });
    const ChartBar day{30, 46, 28, 43, 172'800'000, 1, 1,
                       {{30, 38, 28, first_close}, {42, 46, 41, 43}}};
    int replies = 0;
    s.link.bar(day, [&](const OrderLink::Piece& point, bool closing) {
        if (closing) return;
        if (++replies == 1) {
            check("decision at the smaller close", first_close, point.close);
            check("only the limit has filled", 1, s.signed_position_size());
            if (point.close < 34)
                s.link.order("add", true, none, none, 1, {}, {}, 0);
        } else {
            check("next smaller open", 42, point.close);
            check("whole opening round before the script", expect_add ? 3 : 2,
                  s.signed_position_size());
        }
    });
    s.link.end();
    check("one reply at the smaller close and one at the open", 2, replies);
    const auto lots = s.native_open_lots(day.close);
    const std::size_t count = expect_add ? 3 : 2;
    check("lots after the gap", count, lots.size());
    if (lots.size() != count) return;
    check("limit on the return", 36, lots.front().entry_price);
    if (expect_add) {
        check("market before waiting stop", "add", lots[1].entry_label);
        check("market at the next open", 42, lots[1].entry_price);
    }
    check("waiting stop", "waiting", lots.back().entry_label);
    check("stop at the next open", 42, lots.back().entry_price);
}

// Recorded: imr1, ily1, iks, ilu1. The chart open's reply trades at the first smaller open.
void market_from_chart_open() {
    Strategy s;
    s.begin(true, true);
    s.link.bar({20, 20, 20, 20, 86'400'000, 0, 0}, [&](const OrderLink::Piece&, bool) {
        s.link.order("buy", true, none, none, 1, {}, {}, 0);
    });
    const ChartBar day{22, 29, 21, 25, 172'800'000, 1, 1, {{26, 29, 21, 25}}};
    int replies = 0;
    s.link.bar(day, [&](const OrderLink::Piece& point, bool closing) {
        if (closing) return;
        if (++replies == 1) {
            check("chart opening calculation", 22, point.close);
            s.link.order("sell", false, none, none, 1, {}, {}, 0);
        } else {
            check("first smaller opening calculation", 26, point.close);
            check("sale seen at the smaller open", 0, s.signed_position_size());
        }
    });
    s.link.end();
    check("only the two opens reply", 2, replies);
    check("one opening sale", 1u, s.closed_trade_count());
    if (s.closed_trade_count() != 1) return;
    check("buy at the chart open", 22, s.closed_trade(0).entry_price);
    check("sale at the first smaller open", 26, s.closed_trade(0).exit_price);
}

// Recorded: mga:4. Only the limit still reached after the jump trades at the opening price.
void limits_from_small_close() {
    Strategy s;
    s.begin(true, true);
    s.link.bar({60, 60, 60, 60, 86'400'000, 0, 0}, [&](const OrderLink::Piece&, bool) {
        s.link.order("return", true, 73, 78, 1, {}, {}, 0);
    });
    const ChartBar day{60, 80, 58, 66, 172'800'000, 1, 1,
                       {{60, 80, 58, 67}, {70, 72, 65, 66}}};
    s.link.bar(day, [&](const OrderLink::Piece& point, bool closing) {
        if (closing || point.close != 67) return;
        s.link.order("still reached", true, 72, none, 1, {}, {}, 0);
        s.link.order("no longer reached", true, 68, none, 1, {}, {}, 0);
    });
    s.link.end();
    const auto lots = s.native_open_lots(day.close);
    check("return fill and two limits", 3u, lots.size());
    if (lots.size() != 3) return;
    check("limit reached at the open", "still reached", lots[1].entry_label);
    check("opening price for the passed limit", 70, lots[1].entry_price);
    check("other limit on the way down", 68, lots[2].entry_price);
}

// The rule is recorded on TradingView; the prices here are our own. A close that trades at once
// and a limit, both sent at a small close, trade at the next small open, the close first. The
// limit is the older order, and its price lies between that close and that open.
void close_beside_limit() {
    Strategy s;
    s.begin(true, true);
    s.link.bar({100, 100, 100, 100, 86'400'000, 0, 0}, [&](const OrderLink::Piece&, bool) {
        // The stop arms at the high. The limit fills on the way back, before the small close.
        s.link.order("held", true, 102, 104, 1, {}, {}, 0);
    });
    const ChartBar day{100, 104, 96, 97, 172'800'000, 1, 1,
                       {{100, 104, 99, 101}, {97, 98, 96, 97}}};
    int replies = 0;
    s.link.bar(day, [&](const OrderLink::Piece& point, bool closing) {
        if (closing) return;
        if (++replies == 1) {
            check("calculation at the small close", 101, point.close);
            check("units at the small close", 1, s.signed_position_size());
            s.link.order("beside", true, 99, none, 1, {}, {}, 0);
            s.link.close_all({}, true);
        } else {
            check("calculation at the next small open", 97, point.close);
            check("both have traded before it", 1, s.signed_position_size());
        }
    });
    s.link.end();
    check("one calculation at the small close, one at the open", 2, replies);
    const auto lots = s.native_open_lots(day.close);
    check("one closed trade", 1u, s.closed_trade_count());
    check("one lot left", 1u, lots.size());
    if (s.closed_trade_count() != 1 || lots.size() != 1) return;
    check("closed lot", "held", s.closed_trade(0).entry_id);
    check("close at the next small open", 97, s.closed_trade(0).exit_price);
    check("lot of the limit", "beside", lots[0].entry_label);
    check("limit at the next small open", 97, lots[0].entry_price);
    // With the limit first, two units would have been held for a moment.
    check("largest position", 1, s.max_contracts_held_all());
}

// Recorded: f-st-4, f-st-8. Every stop calculates, but a jump has no round before it.
void every_history_point() {
    Strategy s;
    s.begin(true, false, false, true);
    const ChartBar day{10, 23, 9, 20, 86'400'000, 0, 0,
                       {{13, 15, 9, 12}, {19, 23, 18, 20}}};
    std::vector<double> visits;
    s.link.bar(day, [&](const OrderLink::Piece& point, bool closing) {
        visits.push_back(point.close);
        if (!closing && point.close == 10)
            s.link.order("chart open", true, none, none, 1, {}, {}, 0);
        if (!closing && point.close == 12)
            s.link.order("small close", true, none, none, 1, {}, {}, 0);
    });
    s.link.end();
    const std::vector<double> expected{10, 13, 15, 9, 12, 19, 18, 23, 20};
    check("one calculation per history stop", true, visits == expected);
    const auto lots = s.native_open_lots(day.close);
    check("two orders before jumps", 2u, lots.size());
    if (lots.size() != 2) return;
    check("chart open order at the first smaller open", 13, lots[0].entry_price);
    check("smaller close order at the next smaller open", 19, lots[1].entry_price);
}

void trail_at_small_close() {
    Strategy s;
    s.begin(true);
    s.link.bar({100, 100, 100, 100, 86'400'000, 0, 0}, [&](const OrderLink::Piece&, bool) {
        s.link.entry("buy", true, 94, none, 1, {}, {}, 0);
        OrderLink::Exit exit{};
        exit.id = "trail";
        exit.from_entry = "buy";
        exit.percent = 100;
        exit.qty = exit.limit = exit.stop = exit.profit = exit.loss = exit.trail_points = none;
        exit.trail_price = 96;
        exit.trail_offset = 4;
        s.link.exit(exit);
    });
    // The high comes before the buy. The trail starts on the rebound at
    // 96 and follows the close to 99: the look at a smaller close is recorded.
    const ChartBar day{100, 102, 92, 96, 172'800'000, 1, 1,
                       {{100, 102, 92, 99}, {97, 98, 93, 96}}};
    s.link.bar(day, [](const OrderLink::Piece&, bool) {});
    s.link.end();
    check("one trailing exit", 1u, s.closed_trade_count());
    if (s.closed_trade_count() == 1)
        check("trail from the smaller close", 95, s.closed_trade(0).exit_price);
}

// The rule is recorded on TradingView; the prices here are our own. A stop that the trails' look at
// a small close puts at that very price trades at the next small open.
void stop_put_at_small_close() {
    Strategy s;
    s.begin(true, true);
    const auto trail = [&](double offset) {
        OrderLink::Exit exit{};
        exit.id = "trail"; // on every lot
        exit.percent = 100;
        exit.qty = exit.limit = exit.stop = exit.profit = exit.loss = exit.trail_points = none;
        exit.trail_price = 105;
        exit.trail_offset = offset;
        s.link.exit(exit);
    };
    s.link.bar({100, 100, 100, 100, 86'400'000, 0, 0}, [&](const OrderLink::Piece&, bool) {
        s.link.order("first", true, none, none, 1, {}, {}, 0);
        // The stop arms on the way up to 107. The limit fills on the way back.
        s.link.order("second", true, 104, 106, 1, {}, {}, 0);
        trail(4);
    });
    // The first trail starts at 105 and sells at 103. The second takes over that start with its
    // pause used up, so the way up doesn't halt there, and it starts at the close of 106.
    const ChartBar day{104, 107, 100, 103, 172'800'000, 1, 1,
                       {{104, 107, 100, 106}, {102, 104, 101, 103}}};
    s.link.bar(day, [&](const OrderLink::Piece& point, bool closing) {
        // Without a distance the stop stands at the best price.
        if (!closing && point.close == 100) trail(0);
    });
    s.link.end();
    check("two trailing exits", 2u, s.closed_trade_count());
    if (s.closed_trade_count() != 2) return;
    check("first trail", 103, s.closed_trade(0).exit_price);
    const auto second = s.closed_trade(1);
    check("lot of the second trail", "second", second.entry_id);
    check("stop put at the small close", 102, second.exit_price);
}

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

void margin_fill(const ChartBar& day) {
    Strategy s(555, 50);
    s.begin(true);
    s.link.bar({106, 106, 106, 106, 86'400'000, 0, 0}, [&](const OrderLink::Piece&, bool) {
        s.link.order("held", true, none, none, 10, {}, {}, 0);
    });
    // At the low of 100 the ten units need 500 and have 495.
    s.link.bar(day, [](const OrderLink::Piece&, bool) {});
    s.link.end();
    check("NOT COMPARED: expected one margin trade", 1u, s.closed_trade_count());
    if (s.closed_trade_count() != 1) return;
    // Derived: the five missing are less than one unit's margin.
    const auto trade = s.closed_trade(0);
    check("margin exit", "Margin call", trade.exit_comment);
    check("the call settles at the low", 100, trade.exit_price);
    check("called units", 1, trade.qty);
    check("remaining units", 9, s.signed_position_size());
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

void margin_inside_bar() {
    ChartBar margin{106, 108, 100, 105, 172'800'000, 1, 1};
    margin_fill(margin);
    margin.pieces = {{106, 108, 100, 104}, {104, 107, 103, 105}};
    margin_fill(margin);
}
} // namespace

int main() {
    ChartBar day{102, 120, 88, 106, 172'800'000, 2, 1};
    one_piece(day);
    day.pieces = {{102, 105, 101, 103}, {104, 109, 97, 101}, {109, 111, 104, 106}};
    small_bars(day);
    small_close_and_gap();
    trail_at_small_close();
    stop_put_at_small_close();
    refill_at_small_bars();
    fill_before_small_close(32, true);
    fill_before_small_close(35, false);
    market_from_chart_open();
    limits_from_small_close();
    close_beside_limit();
    every_history_point();
    fill_limit_at_second_extreme(108, "limit close at the first high", 108);
    fill_limit_at_second_extreme(112, "limit close at the last high", 112);
    separate_open(day);
    separate_close(day);
    straddling_open();
    margin_inside_bar();
    return failures ? 1 : 0;
}
