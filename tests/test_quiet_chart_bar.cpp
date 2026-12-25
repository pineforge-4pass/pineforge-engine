// SPDX-License-Identifier: Apache-2.0
// On a chart bar on which nothing can trade, all its smaller bars are kept in one go: an
// open lot sees the lowest and the highest price of them and no other. Behind the bar
// everything is as the walk over every single price leaves it: the lots, the money, the
// extremes of the equity and the digest, to the last bit.
//
// The prices are our own. The walk is the measure: it plays each price in its turn.
#include "../src/native_execution_consumer.hpp"
#include "../src/source/order_link_run.hpp"

#include <pineforge/metrics_fold.hpp>
#include <pineforge/order_action.hpp>
#include <pineforge/source/order_link.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <initializer_list>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace pineforge::source {
struct OrderLinkTest {
    static auto& active(const OrderLink& link) { return *link.run_; }
};
} // namespace pineforge::source

namespace {
using namespace pineforge;
using source::OrderLink;
using source::OrderLinkTest;
using ChartBar = OrderLink::ChartBar;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t day = 86'400'000;
int failures = 0;
order_action::TradeWork counted;

// The same numbers on every machine.
struct Dice {
    std::uint64_t state;
    int operator()(int below) {
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        return static_cast<int>((state >> 33) % static_cast<unsigned>(below));
    }
};

struct Setup {
    double capital = 100'000, margin = 100, tick = 1, fee = 0;
    bool after_fills = false, on_close = false;
};

using Numbers = std::vector<double>;

void add(Numbers& all, std::initializer_list<double> more) { all.insert(all.end(), more); }

void add_digest(Numbers& all, std::uint64_t digest) {
    add(all, {static_cast<double>(digest >> 32), static_cast<double>(digest & 0xffffffffULL)});
}

struct Watched : source::PineStrategyHost {
    // All that a bar can leave behind, number by number.
    Numbers left_behind(const OrderLink& link) const {
        const auto& run = OrderLinkTest::active(link);
        const auto& account = run.account.state();
        const auto& book = run.machine.state();
        const auto best = equity_extremes();
        Numbers all{
            static_cast<double>(book.tick), book.here, run.here, run.destination,
            run.so_far.open, run.so_far.high, run.so_far.low, run.so_far.close,
            static_cast<double>(run.source_time_ms), static_cast<double>(run.source_index),
            static_cast<double>(static_cast<int>(run.phase)), run.at_point ? 1.0 : 0.0,
            account.last, account.gain, account.loss, run.account.equity(account.last),
            run.risk.day_equity().value_or(none),
            best.runup, best.drawdown, best.runup_pct, best.drawdown_pct, min_equity_, max_equity_};
        for (const auto& lot : account.lots)
            add(all, {lot.best, lot.worst, lot.run_up_percent, lot.drawdown_percent});
        for (std::size_t i = 0; i < closed_trade_count(); ++i) {
            const auto trade = closed_trade(i);
            add(all, {trade.entry_price, trade.exit_price, trade.qty, trade.pnl,
                      trade.max_runup, trade.max_drawdown});
        }
        return all;
    }
};

// Plays chart bars through a link of its own, without a feed.
struct Strategy final : Watched {
    OrderLink link{*this};

    Strategy(const Setup& setup, bool quick) {
        syminfo_.tickerid = "paper:spindle";
        syminfo_.mintick = syminfo_mintick_ = setup.tick;
        syminfo_.qty_step = qty_step_ = 1;
        config_.initial_capital = initial_capital_ = setup.capital;
        config_.margin_long = config_.margin_short = setup.margin;
        config_.commission_type = static_cast<int>(CommissionType::PERCENT);
        config_.commission_value = setup.fee;
        config_.pyramiding = 10;
        config_.calc_on_order_fills = setup.after_fills;
        config_.process_orders_on_close = setup.on_close;
        reset_run_state();
        NativeBeginArgs args{};
        args.bar_magnifier = true;
        scheduler_.capture_begin(args);
        link.begin();
        NativeExecutionConsumer::bound(*this).set_quiet_point_match(quick);
    }

    void on_source_bar(const Bar&) override {
        throw std::logic_error("unexpected second script callback");
    }
};

// Twelve bars with one lot from 100. A day between 97 and 105 puts four prices on their tick,
// however many smaller bars it has: its opening, its lowest, its highest and its close. So ten
// days need forty. The first two bars open the lot. A library without assertions counts none.
void prices_of_a_day(const char* what, bool smaller, bool stop) {
    Strategy s({}, true);
    s.link.bar({100, 100, 100, 100, day, 0, 0}, [&](const OrderLink::Piece&, bool) {
        s.link.entry("lot", true, none, none, 1, {}, {}, 0);
        if (!stop) return;
        OrderLink::Exit exit{};
        exit.id = "far away";
        exit.percent = 100;
        exit.qty = exit.limit = exit.profit = exit.loss = none;
        exit.trail_price = exit.trail_points = exit.trail_offset = none;
        exit.stop = 50;
        s.link.exit(exit);
    });
    ChartBar bar{100, 105, 97, 102, 2 * day, 1, 1};
    if (smaller)
        bar.pieces = {{100, 103, 99, 101}, {101, 105, 100, 104}, {104, 104, 98, 99},
                      {99, 101, 97, 100}, {100, 102, 99, 101}, {101, 103, 100, 102}};
    std::uint64_t before = 0;
    for (; bar.index < 12; ++bar.index, ++bar.day, bar.time_ms += day) {
        if (bar.index == 2) before = counted.marks;
        s.link.bar(bar, [](const OrderLink::Piece&, bool) {});
    }
    const auto prices = counted.marks - before;
    const auto held = OrderLinkTest::active(s.link).account.state().lots.size();
    s.link.end();
    std::printf("%s: %llu prices put on their tick in ten bars%s\n", what,
                static_cast<unsigned long long>(prices), before ? "" : ", none is counted here");
    if (prices <= 40 && held == 1) return;
    ++failures;
    std::printf("FAIL %s: expected at most 40 prices and one lot, got %zu lots\n", what, held);
}

// One to six smaller bars. Now and then one opens away from the last close, and the chart
// opens or closes at a price of its own. The prices lie between the ticks.
ChartBar chart_bar(Dice& dice, int& tenths, int index) {
    const auto price = [](int count) { return count / 10.0; };
    ChartBar bar{};
    bar.time_ms = (index + 1) * day;
    bar.index = index;
    bar.day = index / 5;
    if (tenths < 700) tenths += 150;
    if (tenths > 1400) tenths -= 150;
    const int start = tenths;
    int top = start, bottom = start;
    const int count = std::max(1, dice(7));
    std::vector<OrderLink::Piece> pieces;
    for (int i = 0; i < count; ++i) {
        if (i && !dice(6)) tenths += dice(31) - 15;
        const int open = tenths, close = open + dice(31) - 15;
        const int high = std::max(open, close) + dice(10), low = std::min(open, close) - dice(10);
        pieces.push_back({price(open), price(high), price(low), price(close)});
        top = std::max(top, high);
        bottom = std::min(bottom, low);
        tenths = close;
    }
    bar.open = price(count > 1 && !dice(8) ? start + 7 : start);
    bar.close = price(count > 1 && !dice(8) ? tenths - 7 : tenths);
    bar.high = std::max({price(top), bar.open, bar.close});
    bar.low = std::min({price(bottom), bar.open, bar.close});
    bar.pieces = std::move(pieces);
    return bar;
}

// One call in every second calculation: most of the bars behind it stay quiet. "A" always buys
// and "B" always sells: a waiting entry can't be sent anew in the other direction.
void send(OrderLink& link, Dice& dice, double price) {
    const bool buys = dice(2);
    const auto away = [&](int least) { return (buys ? 1 : -1) * (least + dice(12)); };
    const std::string id = buys ? "A" : "B";
    OrderLink::Exit exit{};
    exit.id = "out of " + id;
    exit.from_entry = id;
    exit.percent = 100;
    exit.qty = exit.limit = exit.stop = exit.profit = exit.loss = none;
    exit.trail_price = exit.trail_points = exit.trail_offset = none;
    switch (dice(16)) {
    case 0: case 1: case 2:
        return link.entry(id, buys, none, none, 1 + dice(3), {}, {}, 0);
    case 3:
        return link.entry(id, buys, price - away(1), none, 1, {}, {}, 0);
    case 4:
        return link.entry(id, buys, none, price + away(1), 1, {}, {}, 0);
    case 5:
        exit.stop = price - away(2);
        exit.limit = price + away(2);
        return link.exit(exit);
    case 6:
        exit.trail_points = 2 + dice(12);
        exit.trail_offset = 2 + dice(12);
        return link.exit(exit);
    case 7:
        return dice(3) ? link.close(id, {}, none, 100, false, 1) : link.cancel(id);
    default:
        return;
    }
}

struct Played {
    std::vector<Numbers> bars;
    std::string error;
    std::uint64_t work = 0; // looks at a lot
    std::size_t trades = 0;
    double exit = none; // of the last trade
};

// `bar_at` gives each bar by its number, and `calls` is the script behind it.
template<class BarAt, class Calls>
Played play(const Setup& setup, bool quick, int count, const BarAt& bar_at, const Calls& calls) {
    Played out;
    Strategy s(setup, quick);
    const auto before = counted.lot_looks;
    try {
        for (int i = 0; i < count; ++i) {
            const ChartBar bar = bar_at(i);
            s.link.bar(bar, [&](const OrderLink::Piece& so_far, bool) { calls(s.link, so_far.close); });
            out.bars.push_back(s.left_behind(s.link));
            BrokerStateHashSink digest;
            s.link.hash_state(digest);
            add_digest(out.bars.back(), digest.h);
        }
        s.link.end();
    } catch (const std::exception& error) {
        out.error = error.what();
    }
    out.work = counted.lot_looks - before;
    out.trades = s.closed_trade_count();
    if (out.trades) out.exit = s.closed_trade(out.trades - 1).exit_price;
    return out;
}

// With `calls` a program of random calls. Without them ten units from 100, bought with all
// there is.
Played play(const Setup& setup, std::uint64_t seed, bool quick, bool calls) {
    Dice dice{seed};
    int tenths = 1000, calculations = 0;
    const auto bar_at = [&](int i) {
        return i ? chart_bar(dice, tenths, i) : ChartBar{100, 100, 100, 100, day, 0, 0};
    };
    return play(setup, quick, 60, bar_at, [&](OrderLink& link, double price) {
        const bool first = !calculations++;
        if (!calls) {
            if (first) link.entry("all", true, none, none, 10, {}, {}, 0);
            return;
        }
        if (first && !dice(3)) link.most_drawdown(5 + dice(40), false);
        if (first && !dice(3)) link.most_loss_per_day(5 + dice(20), false);
        if (first && !dice(5)) link.most_fills_per_day(1 + dice(4));
        send(link, dice, price);
    });
}

bool same(const std::string& what, const Played& walked, const Played& kept) {
    if (!walked.error.empty() || walked.error != kept.error || walked.bars.size() != kept.bars.size()) {
        ++failures;
        std::printf("FAIL %s: walked %zu bars '%s', kept %zu bars '%s'\n", what.c_str(), walked.bars.size(),
                    walked.error.c_str(), kept.bars.size(), kept.error.c_str());
        return false;
    }
    for (std::size_t bar = 0; bar < walked.bars.size(); ++bar) {
        const auto &a = walked.bars[bar], &b = kept.bars[bar];
        for (std::size_t i = 0; i < std::max(a.size(), b.size()); ++i) {
            if (a.size() == b.size() && !std::memcmp(&a[i], &b[i], sizeof a[i])) continue;
            ++failures;
            std::printf("FAIL %s, bar %zu, number %zu: walked %.17g of %zu, kept %.17g of %zu\n", what.c_str(),
                        bar, i, i < a.size() ? a[i] : none, a.size(), i < b.size() ? b[i] : none, b.size());
            return false;
        }
    }
    return true;
}

void random_programs() {
    std::uint64_t walked = 0, kept = 0;
    std::size_t trades = 0;
    for (std::uint64_t seed = 1; seed <= 300; ++seed) {
        Dice dice{seed * 1000};
        Setup setup;
        setup.tick = dice(2) ? 1 : 0.25;
        setup.margin = dice(3) * 50;
        setup.capital = dice(2) ? 100'000 : 600;
        setup.fee = dice(2) ? 0.1 : 0;
        setup.after_fills = !dice(4);
        setup.on_close = !dice(4);
        const auto full = play(setup, seed, false, true), quick = play(setup, seed, true, true);
        same("program " + std::to_string(seed), full, quick);
        walked += full.work;
        kept += quick.work;
        trades += full.trades;
    }
    std::printf("random programs: %zu trades, %llu looks at a lot in the walk, %llu in one go\n", trades,
                static_cast<unsigned long long>(walked), static_cast<unsigned long long>(kept));
    if (trades > 300 && kept < walked) return;
    ++failures;
    std::printf("FAIL random programs: too few trades, or no bar was kept in one go\n");
}

// Ten units at 100 take all of 1,000 at a margin of 100 percent. At each price the need and
// the equity are the same number, and only their last digits say whether a call comes. So
// two prices can't answer for those between them.
void bought_with_all_there_is() {
    Setup setup;
    setup.capital = 1000;
    setup.tick = 0.1;
    std::uint64_t walked = 0, kept = 0;
    for (std::uint64_t seed = 1; seed <= 40; ++seed) {
        const auto full = play(setup, seed, false, false), quick = play(setup, seed, true, false);
        same("all there is, " + std::to_string(seed), full, quick);
        walked += full.work;
        kept += quick.work;
    }
    std::printf("all there is: %llu looks at a lot in the walk, %llu in one go\n",
                static_cast<unsigned long long>(walked), static_cast<unsigned long long>(kept));
    if (kept && kept < walked) return;
    ++failures;
    std::printf("FAIL all there is: nothing was bought, or no bar was kept\n");
}

// Ten units from 100. Of the 1,000 a day may lose 50, or five percent. Of sixty smaller bars
// each stays between 99 and 101, but for one in the middle. There a price five against the units
// takes the 50, and they are closed at it. A price four against them takes 40.
void a_loss_in_the_middle(bool percent, double way, double against) {
    Setup setup;
    setup.capital = 1000;
    setup.margin = 0;
    const double farthest = 100 - way * against;
    const auto bar_at = [&](int i) {
        ChartBar bar{100, 100, 100, 100, (i + 1) * day, i, i};
        if (i < 2) return bar;
        bar.pieces.assign(60, {100, 101, 99, 100});
        (way > 0 ? bar.pieces[30].low : bar.pieces[30].high) = farthest;
        bar.high = std::max(101.0, farthest);
        bar.low = std::min(99.0, farthest);
        return bar;
    };
    Played out[2];
    for (const bool quick : {false, true}) {
        int calculations = 0;
        out[quick] = play(setup, quick, 4, bar_at, [&](OrderLink& link, double) {
            if (calculations++) return;
            link.most_loss_per_day(percent ? 5 : 50, percent);
            link.entry("held", way > 0, none, none, 10, {}, {}, 0);
        });
    }
    const std::string what = std::string("a day's loss ") + (percent ? "in percent, " : "in cash, ")
        + (way > 0 ? "long, " : "short, ") + std::to_string(static_cast<int>(against)) + " against";
    if (!same(what, out[0], out[1])) return;
    const bool closed = out[1].trades == 1 && out[1].exit == farthest;
    // The bar that closes them is walked, so the lot sees each new price as in the walk. Of
    // the others it sees the lowest and the highest, and the walk has one more on its way.
    const bool fewer = closed ? out[1].work <= out[0].work : out[1].work < out[0].work;
    if (closed == (against == 5) && out[1].trades < 2 && fewer) return;
    ++failures;
    std::printf("FAIL %s: %zu trades, the last one out at %.17g, %llu looks at a lot, %llu in the walk\n",
                what.c_str(), out[1].trades, out[1].exit, static_cast<unsigned long long>(out[1].work),
                static_cast<unsigned long long>(out[0].work));
}

// The way of a released script: the run hands over the smaller bars of its own feed, and
// every bar leaves its digest.
struct Script final : Watched {
    std::vector<Numbers> bars;

    explicit Script(bool quick) {
        attach_pine_execution_adapter();
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1);
        source::PineStrategyConfig config;
        config.initial_capital = 10'000;
        config.pyramiding = 3;
        configure_pine_strategy(config);
        set_pine_risk_max_intraday_loss(60, false);
        set_broker_state_hash_recording(true);
        NativeExecutionConsumer::bound(*this).set_quiet_point_match(quick);
    }

    void on_source_bar(const Bar& bar) override {
        const auto calculation = bars.size() % 10;
        bars.push_back(left_behind(link_));
        if (calculation == 0) strategy_entry("A", true, none, none, 2);
        if (calculation == 1) strategy_exit("pair", "A", bar.close + 9, bar.close - 9);
        if (calculation == 4) strategy_entry("B", true, none, none, 1);
        if (calculation == 5) strategy_exit("ride", "B", none, none, 4, 3);
        if (calculation == 8) strategy_entry("A", false, none, none, 2);
    }

    const auto& digests() const { return broker_state_hashes_; }
};

void whole_run() {
    std::vector<Bar> minutes;
    Dice dice{11};
    int tenths = 1000;
    for (int i = 0; i < 6000; ++i) {
        if (tenths < 700) tenths += 5;
        const int open = tenths, close = open + dice(9) - 4;
        const int high = std::max(open, close) + dice(3), low = std::min(open, close) - dice(3);
        minutes.push_back({open / 10.0, high / 10.0, low / 10.0, close / 10.0, 1,
                           1'736'121'600'000 + i * std::int64_t{60'000}});
        tenths = close;
    }
    Played out[2];
    for (const bool quick : {false, true}) {
        Script script(quick);
        const auto before = counted.lot_looks;
        script.run(minutes.data(), static_cast<int>(minutes.size()), "1", "60", true);
        auto& played = out[quick];
        played.bars = script.bars;
        played.bars.emplace_back();
        for (const auto digest : script.digests()) add_digest(played.bars.back(), digest);
        played.error = script.last_error();
        played.work = counted.lot_looks - before;
        played.trades = script.closed_trade_count();
    }
    if (!same("whole run", out[0], out[1])) return;
    std::printf("whole run: %zu calculations, %zu digests, %zu trades, %llu looks at a lot in the walk, "
                "%llu in one go\n", out[0].bars.size() - 1, out[0].bars.back().size() / 2, out[0].trades,
                static_cast<unsigned long long>(out[0].work), static_cast<unsigned long long>(out[1].work));
    // A hundred hours of sixty minutes.
    if (out[0].bars.size() == 101 && out[0].bars.back().size() == 200 && out[0].trades > 10
        && out[1].work < out[0].work) return;
    ++failures;
    std::printf("FAIL whole run: expected 100 calculations and digests, and fewer looks\n");
}

// The equity stood between 1,000 and 1,100: a rise of 100 and a fall of 100. With 1,050 closed
// an open result between -50 and 50 stays inside. One more on either side is a new record.
void extremes_that_stay() {
    const metrics::EquityExtremes seen{100, 100, 10, 100.0 / 1100 * 100};
    const auto row = [&](const char* what, bool expected, double closed, double least, double most) {
        if (seen.covers(closed, least, most, 1000, 1100) == expected) return;
        ++failures;
        std::printf("FAIL extremes: %s\n", what);
    };
    row("inside", true, 1050, -50, 50);
    row("a deeper fall", false, 1050, -51, 50);
    row("a higher rise", false, 1050, -50, 51);
    row("closed below the low", false, 990, -1, 9);
    row("closed above the peak", false, 1110, -9, 1);

    // Whatever it covers leaves every number as it is.
    Dice dice{5};
    int covered = 0;
    for (int round = 0; round < 20'000; ++round) {
        metrics::EquityExtremes best;
        double low = 1000, peak = 1000;
        const auto open = [&] { return (dice(2001) - 1000) / 7.0; };
        for (int i = 0; i < 6; ++i) {
            const double closed = 1000 + dice(3) - 1;
            best.halt(closed, open(), low, peak);
        }
        const double closed = 1000 + dice(3) - 1;
        double least = open() / 2, most = open() / 2;
        if (least > most) std::swap(least, most);
        if (!best.covers(closed, least, most, low, peak)) continue;
        ++covered;
        auto after = best;
        double low_after = low, peak_after = peak;
        for (int i = 0; i <= 8; ++i) {
            const double between = i < 8 ? least + (most - least) * i / 8 : most;
            after.halt(closed, between, low_after, peak_after);
        }
        if (!std::memcmp(&after, &best, sizeof best) && low_after == low && peak_after == peak) continue;
        ++failures;
        std::printf("FAIL extremes: round %d moves a number\n", round);
        return;
    }
    std::printf("extremes: %d of 20000 ranges covered\n", covered);
    if (covered > 1000) return;
    ++failures;
    std::printf("FAIL extremes: too few ranges covered\n");
}
} // namespace

int main() {
    order_action::TradeWork::active = &counted;
    prices_of_a_day("one lot, six smaller bars", true, false);
    prices_of_a_day("one lot with a stop far away", true, true);
    prices_of_a_day("one lot, the chart bar alone", false, false);
    extremes_that_stay();
    for (const bool percent : {false, true})
        for (const double way : {1.0, -1.0})
            for (const double against : {4.0, 5.0}) a_loss_in_the_middle(percent, way, against);
    random_programs();
    bought_with_all_there_is();
    whole_run();
    if (failures) std::printf("%d failures\n", failures);
    return failures ? 1 : 0;
}
