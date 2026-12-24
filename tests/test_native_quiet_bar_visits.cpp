// SPDX-License-Identifier: Apache-2.0
// On a bar where nothing can trade the driver walks none of its four prices. They take their
// numbers together, however many orders wait, and a close of a roster is one of them. Exits that
// are sent anew for every bar meet their lot at its first price. The bar leaves the same as a
// walk: the digest, the number and the time of the last price, the bar so far, the rows of the
// log, a lot's best and worst, and the least gain that its entry fee is taken from. A program can
// read that behind every bar and behind every smaller bar. If something trades at the opening or
// on a way, the rest of the bar behind it is kept like a quiet bar.
#include "../src/native_execution_consumer.hpp"
#include "native_current_fixture.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace pineforge {
inline namespace engine_script_run_v23 {
struct NativeExecutionConsumerProbe {
    // Does the bar go by together with others? This is no question to the run.
    static bool goes_by(const NativeExecutionConsumer& run) {
        return run.watch_ == NativeExecutionConsumer::Watch::Owed;
    }
};
}  // inline namespace engine_script_run_v23
}  // namespace pineforge

namespace {
using namespace r4_test;

// What a program can read of the way behind it: the digest, the number of the last price, its
// time, the prices that no log has kept, the samples, and the bar so far.
using Read = std::tuple<std::uint64_t, std::uint64_t, std::int64_t, std::uint64_t, std::uint64_t,
                        std::array<double, 5>>;

struct Listener : Host {
    std::vector<Read> reads;
    std::uint64_t walked = 0; // one for each price that is walked and for each closing calculation
    std::function<void(Host&)> after_fills; // where a run also calculates at each stop with fills

    void read(const NativeDecisionContext& at) {
        const Bar bar = current_partial_bar().value_or(Bar{});
        reads.push_back(Read{native_continuation_hash(), at.coordinate.ordinal, at.decision_floor_ms,
                             native_events_dropped(NativeEventKind::Driver),
                             at.driver_statistics.sample_ticks_processed,
                             std::array<double, 5>{bar.open, bar.high, bar.low, bar.close, bar.volume}});
    }
    void on_native_bar(const Bar& bar, const NativeDecisionContext& at) override {
        Host::on_native_bar(bar, at);
        read(at);
    }
    void on_native_recalculate(const Bar& bar, const NativeDecisionContext& at, NativeCalculationReason reason,
                               const no::ExecutionAppliedEvent* cause) override {
        if (!cause) return Host::on_native_recalculate(bar, at, reason, cause);
        enter();
        if (after_fills) after_fills(*this);
        --depth;
    }
    void on_native_sub_bar(const Bar&, const NativeDecisionContext& at) override { read(at); }
    void observe_native_halt(double, double) override { ++walked; }
};

// One price in the log.
using Row = std::tuple<std::uint64_t, int, int, std::array<std::int64_t, 7>, NativePriceProvenance,
                       NativePathPhase, NativeCompletionKind, int, double, bool, bool>;

std::vector<Row> prices(const Host& host) {
    std::vector<Row> out;
    for (const auto& event : host.native_events(0)) {
        if (!event.driver) continue;
        const auto& point = *event.driver;
        const auto& at = point.coordinate;
        out.push_back(Row{at.ordinal, at.interval_index, at.input_interval_index,
                          std::array<std::int64_t, 7>{at.open_ms, at.eligible_open_ms, at.last_traded_close_ms,
                                                      at.next_period_open_ms, at.next_input_open_ms,
                                                      at.effective_time_ms, at.source_price_time_ms},
                          at.provenance, at.path_phase, at.completion, int(at.distribution_point),
                          point.raw_price, point.matching, point.excursion});
    }
    return out;
}

struct Work {
    std::uint64_t prices = 0, walked = 0;
};

Work work(const Listener& host) {
    return {NativeExecutionConsumer::bound(host).quiet_points(), host.walked};
}

NativeRunSpec settings(double fee = 0) {
    auto s = spec("quiet-bar", fee);
    s.close_execution = NativeCloseExecution::NextEligiblePoint;
    return s;
}

// Five smaller bars walk the way of each bar. With `prints` their prices are samples: each is
// a print of its own, with no path from one to the next.
void with_minutes(NativeRunSpec& s, std::vector<Bar> minutes, bool prints = false) {
    s.input_tf = s.script_tf = "5";
    IntrabarPath::lower_tf path;
    path.bars = std::move(minutes);
    path.tf = "1";
    if (prints) path.sample_eligibility = IntrabarPath::SampleEligibility::DistributionSamples;
    s.intrabar.value = std::move(path);
}

void start(Host& host, const NativeRunSpec& s, const std::vector<Bar>& bars) {
    REQUIRE(host.configure_native(s).status == NativeSetupStatus::Applied);
    host.run(bars.data(), int(bars.size()));
    completed(host);
}

std::vector<Bar> level(int count, int minutes, double far = 1) {
    std::vector<Bar> bars;
    for (int i = 0; i < count; ++i)
        bars.push_back({100, 100 + far, 100 - far, 100, 1, T + int64_t(i) * minutes * 60000});
    return bars;
}

// A stop and a target for the units held. Sent again, they take the place of the older two.
struct Exits {
    std::array<std::optional<no::RequestHandle>, 2> sent;

    void send(Host& h, double units, double stop, double target) {
        std::array<no::Request, 2> exits{reduce(units, "stop"), reduce(units, "target")};
        exits[0].trigger = no::Stop{stop};
        exits[1].trigger = no::Limit{target};
        for (std::size_t i = 0; i < exits.size(); ++i) {
            if (!sent[i]) {
                sent[i] = put(h, exits[i]);
                continue;
            }
            const auto out = h.replace(*sent[i], exits[i]);
            REQUIRE(out.status == no::ReplaceStatus::Replaced && out.successor);
            sent[i] = out.successor;
        }
    }
};

// A purchase waits at 80, or one unit is held between a stop at 90 and a target at 110. The
// two are sent once, or anew at every calculation.
enum class Orders { waiting, held, resent };

void visits(int bars, bool smaller, Orders orders) {
    auto s = settings();
    if (smaller) with_minutes(s, level(5 * bars, 1));
    Listener host;
    Exits exits;
    Work before, after;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            auto entry = tx(1);
            if (orders == Orders::waiting) entry.trigger = no::Limit{80};
            put(h, entry);
        } else if (orders == Orders::resent || (orders == Orders::held && h.calculations == 2)) {
            exits.send(h, 1, 90, 110);
        }
        if (h.calculations == 4) before = work(host);
        if (h.calculations == bars) after = work(host);
    };
    start(host, s, level(bars, smaller ? 5 : 1));
    // From the fifth bar on nothing trades.
    const std::uint64_t quiet = bars - 4, ways = quiet * (smaller ? 5 : 1);
    CHECK(after.prices - before.prices == 4 * ways);
    // No price of them is walked. What is left is the closing calculation of each bar.
    CHECK(after.walked - before.walked == quiet);
    // Both meet the lot at the first price behind each call, one event for each. No bar comes
    // behind the last call.
    const std::size_t calls = orders == Orders::waiting ? 0 : orders == Orders::held ? 1 : std::size_t(bars - 2);
    CHECK(events<no::CloseBoundEvent>(host).size() == 2 * calls);
}

// The lot can be on a roster, and a close of that roster waits: at a stop, or as a trail that
// stays 20 behind the best price. Or the roster has an order far away instead, and nothing of it
// is held: then its stop waits for that lot.
enum class Roster { none, stop, trail, without_a_lot };

struct Play {
    bool buy = true, turns_first = true, smaller = false, resent = false, prints = false;
    double fee = 0;
    bool log = true;
    Roster roster = Roster::none;
};

struct Kept {
    double best = 0, worst = 0;
    std::uint64_t quiet = 0;
    std::vector<Read> reads;
    std::vector<Row> rows;
};

// Two units are bought at 101 on the way up from 100. The five bars behind it are quiet. They
// reach 112, so a unit's best is 11. None falls below 102. If the first of them all, the bar
// of the entry, turns down before it goes up, no price is below 101 and the trade is never at
// a loss. If it goes up first, its low of 100 is a loss of 1 a unit. A sale is the mirror
// image about 100. Of five smaller bars the first goes the whole way of its bar and the
// others stand still at its close.
Kept hold(const Play& play, bool quick) {
    const double way = play.buy ? 1 : -1;
    const auto at = [&](double price) { return 100 + way * (price - 100); };
    const auto bar = [&](double open, double high, double low, double close, int i) -> Bar {
        return {at(open), at(play.buy ? high : low), at(play.buy ? low : high), at(close), 1,
                T + int64_t(i) * (play.smaller ? 5 : 1) * 60000};
    };
    const std::vector<Bar> bars{
        bar(100, 100, 100, 100, 0), bar(100, 105, 100, 104, 1), bar(104, 108, 103, 106, 2),
        bar(106, 107, 102, 103, 3), bar(103, 112, 103, 110, 4), bar(110, 111, 104, 105, 5),
        bar(105, 106, 103, 104, 6), bar(104, 104, 104, 104, 7)};
    auto s = settings(play.fee);
    s.path_order = play.buy == play.turns_first ? NativePathOrder::LowFirst : NativePathOrder::HighFirst;
    if (!play.log) s.event_retention = NativeEventRetention::Window;
    if (play.smaller) {
        std::vector<Bar> minutes;
        for (const auto& whole : bars) {
            minutes.push_back(whole);
            for (int i = 1; i < 5; ++i)
                minutes.push_back({whole.close, whole.close, whole.close, whole.close, 1,
                                   whole.timestamp + i * 60000});
        }
        with_minutes(s, std::move(minutes), play.prints);
    }
    Listener host;
    NativeExecutionConsumer::bound(host).set_quiet_point_match(quick);
    Exits exits;
    no::CohortHandle roster;
    Kept kept;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            auto entry = tx(2 * way), far = tx(2 * way, "far");
            entry.trigger = no::Stop{at(101)};
            far.trigger = no::Limit{at(50)};
            const auto lot = put(h, entry), waits = put(h, far);
            if (play.roster != Roster::none)
                h.cohort_add(roster = h.cohort_open(), play.roster == Roster::without_a_lot ? waits : lot);
        }
        if (h.calculations == 2) {
            kept.quiet = work(host).prices;
            if (play.roster != Roster::none) {
                no::Request close{no::HostSized{no::HostSizedKind::Close, std::nullopt}, "roster", ""};
                close.owner = no::BindCohort{roster};
                if (play.roster == Roster::trail) close.trigger = no::Trail{20};
                else close.trigger = no::Stop{at(90)};
                put(h, close);
            }
        }
        if (play.resent && h.calculations > 1 && h.calculations < 7) exits.send(h, 2, at(90), at(120));
        if (h.calculations == 7) {
            kept.quiet = work(host).prices - kept.quiet;
            put(h, flat());
        }
    };
    start(host, s, bars);
    REQUIRE(host.trade_count() == 1);
    const auto trade = host.get_trade(0);
    kept.best = trade.max_runup;
    kept.worst = trade.max_drawdown;
    kept.reads = std::move(host.reads);
    kept.rows = prices(host);
    return kept;
}

// Eight bars have 32 prices, their forty smaller ones 160. The log has a row for each, and a
// run without a log counts them. Behind each bar a program reads once, and behind each smaller
// bar once more. The five bars are quiet, or their 25 smaller ones. A trail has a new best price
// on two of them, 108 and 112. There the opening and the two ways to that price are walked.
void same(const Play& play, const Kept& quick, const Kept& full) {
    const std::size_t all = play.smaller ? 160 : 32;
    const std::uint64_t quiet = (play.smaller ? 100 : 20) - (play.roster == Roster::trail ? 2 * 3 : 0);
    CHECK(quick.quiet == quiet && full.quiet == 0);
    CHECK(quick.reads.size() == (play.smaller ? 48 : 8) && quick.reads == full.reads);
    CHECK(quick.rows.size() == (play.log ? all : 0) && quick.rows == full.rows);
    CHECK(std::get<3>(quick.reads.back()) == (play.log ? 0 : all));
}

void lot(Play play) {
    for (const bool log : {true, false})
        for (const double fee : {0.0, 4.0}) {
            play.log = log;
            play.fee = fee;
            const auto quick = hold(play, true), full = hold(play, false);
            same(play, quick, full);
            // A fee of 4 for the order is 2 for each of the two units. It comes off the best
            // and goes on top of the worst: (11 - 2) x 2, and (0 + 2) x 2 or (1 + 2) x 2.
            // expectation corrected: 2 -> 4 for the lot never at a loss, because its worst is
            // "The adverse excursion plus the entry share", and that excursion is never below
            // 0 (docs/pages/pine-to-native.md), as in version 1.16.0.
            const double best = fee ? 18 : 22;
            const double worst = play.turns_first ? (fee ? 4 : 0) : (fee ? 6 : 2);
            for (const auto* kept : {&quick, &full}) CHECK(kept->best == best && kept->worst == worst);
        }
}

// From print to print no path departs.
void samples() {
    Play play;
    play.smaller = play.resent = play.prints = true;
    for (const bool log : {true, false}) {
        play.log = log;
        same(play, hold(play, true), hold(play, false));
    }
}

// Four units are bought at 100. The third bar stands at 2^1022, where they are worth no finite sum, and a
// look at the limits passes over it. The fourth one falls from 100 to 60. If the run may lose 100, it has
// lost 160 there: "the breach closes the book ... at the point it was measured at"
// (tests/test_native_risk_limits.cpp). If it may only have so many fills a day, the program's own close
// trades at the next opening. The price of the purchase, the one of the sale, and its bar.
template<class Program>
std::array<double, 3> sold_behind_a_far_price(bool loss, bool quick) {
    constexpr double far = 0x1p1022;
    const std::vector<Bar> bars{{100, 100, 100, 100, 1, T}, {100, 101, 99, 100, 1, T + 60000},
                                {far, far, far, far, 1, T + 120000}, {100, 100, 60, 60, 1, T + 180000},
                                {60, 60, 60, 60, 1, T + 240000}, {60, 60, 60, 60, 1, T + 300000}};
    auto s = settings();
    s.event_retention = NativeEventRetention::Window;
    s.risk = NativeRiskLimits{};
    s.risk->action = NativeRiskAction::FlattenAndBlock;
    if (loss) s.risk->max_drawdown = NativeLossLimit{100, false};
    else s.risk->max_fills_per_day = 100;
    Program host;
    NativeExecutionConsumer::bound(host).set_quiet_point_match(quick);
    host.calculation = [](Host& h) {
        if (h.calculations == 1) put(h, tx(4));
        if (h.calculations == 4) put(h, flat());
    };
    start(host, s, bars);
    REQUIRE(host.trade_count() == 1);
    const auto trade = host.get_trade(0);
    return {trade.entry_price, trade.exit_price, double(trade.exit_bar_index)};
}

// Where each price is walked, where quiet prices aren't, and where quiet bars go by together.
void a_sum_that_is_no_number() {
    for (const bool loss : {true, false}) {
        const std::array<double, 3> want{100, 60, loss ? 3.0 : 4.0};
        CHECK(sold_behind_a_far_price<Listener>(loss, false) == want);
        CHECK(sold_behind_a_far_price<Listener>(loss, true) == want);
        CHECK(sold_behind_a_far_price<Host>(loss, true) == want);
    }
}

// Each bar goes from 100 to 102, to 98 and back. It walks this way itself, or five smaller bars
// walk it one behind the other, on a path or print by print.
enum class Path { bar, minutes, prints };

// A unit is bought on every other bar and sold at the opening of the next one. It is bought at
// the opening, or at a stop at 101 on the first way. Or it is bought at the opening, and a stop
// and a target far away are sent as soon as its fill is told.
enum class Entry { opening, way, answered };

struct Turns {
    std::vector<Work> bars; // what each of them has cost
    std::vector<Read> reads;
    std::vector<Row> rows;
    std::vector<std::array<double, 4>> trades; // bought, sold, best and worst
};

Turns turns(int bars, Entry entry, Path path, bool log, bool quick, bool later) {
    auto s = settings(1);
    s.path_order = NativePathOrder::HighFirst;
    s.order_rules.fills_told_at_next_price = later;
    if (!log) s.event_retention = NativeEventRetention::Window;
    if (path != Path::bar) with_minutes(s, level(5 * bars, 1, 2), path == Path::prints);
    Listener host;
    NativeExecutionConsumer::bound(host).set_quiet_point_match(quick);
    Turns out;
    Work before;
    host.calculation = [&](Host& h) {
        const Work now = work(host);
        out.bars.push_back({now.prices - before.prices, now.walked - before.walked});
        before = now;
        auto next = h.calculations % 2 ? tx(1) : flat();
        if (h.calculations % 2 && entry == Entry::way) next.trigger = no::Stop{101};
        put(h, next);
    };
    if (entry == Entry::answered)
        host.notification = [](Host& h, const no::ExecutionAppliedEvent& fill) {
            if (fill.request().label == "open") Exits{}.send(h, 1, 90, 110);
        };
    start(host, s, level(bars, path == Path::bar ? 1 : 5, 2));
    for (int i = 0; i < host.trade_count(); ++i) {
        const auto trade = host.get_trade(i);
        out.trades.push_back({trade.entry_price, trade.exit_price, trade.max_runup, trade.max_drawdown});
    }
    out.reads = std::move(host.reads);
    out.rows = prices(host);
    return out;
}

// The opening is walked, because something trades there. A stop on the first way needs that way
// as well, and so do exits that meet the lot on it. Nothing behind that is walked. `later`: the
// program hears of a fill at the bar's next price.
void rest(Entry entry, Path path, bool later = false) {
    constexpr int bars = 21;
    const std::size_t all = path == Path::bar ? 4 : 20;
    for (const bool log : {true, false}) {
        const auto quick = turns(bars, entry, path, log, true, later),
                   full = turns(bars, entry, path, log, false, later);
        REQUIRE(quick.bars.size() == bars && full.bars.size() == bars);
        // The second bar buys, the third one sells. Each has a closing calculation, too.
        for (std::size_t i = 1; i < bars; ++i) {
            const std::size_t walked = i % 2 && entry != Entry::opening ? 2 : 1;
            CHECK(quick.bars[i].walked == walked + 1 && quick.bars[i].prices == all - walked);
            CHECK(full.bars[i].walked == all + 1 && full.bars[i].prices == 0);
        }
        CHECK(quick.reads.size() == (path == Path::bar ? bars : 6 * bars) && quick.reads == full.reads);
        CHECK(quick.rows.size() == (log ? all * bars : 0) && quick.rows == full.rows);
        CHECK(quick.trades.size() == bars / 2 && quick.trades == full.trades);
        if (path == Path::prints) continue; // there a stop trades at the print behind it
        // Bought at 100 a unit is at best 2 above it and at worst 2 below. Bought at 101 that is
        // 1 and 3. A fee of 1 comes off the best and goes on top of the worst.
        const std::array<double, 4> trade = entry == Entry::way ? std::array<double, 4>{101, 100, 0, 4}
                                                                : std::array<double, 4>{100, 100, 1, 3};
        for (const auto& each : quick.trades) CHECK(each == trade);
    }
}

// A unit is bought at 99 on the way from 100 to 98. The calculation behind that way buys another
// one at 98, where the rest of the bar begins. The first unit has lost 1 there, the second one
// nothing. The rest goes to 110 and ends at 104, where both are sold. So their best is 11 and 12.
// A fee comes off the best and goes on top of the worst, also where the worst is the price at
// which the unit was booked. A sale is the mirror image about 100.
void bought_where_the_rest_begins(bool buy) {
    const double way = buy ? 1 : -1;
    const auto at = [&](double price) { return 100 + way * (price - 100); };
    const std::vector<Bar> bars{{100, 100, 100, 100, 1, T},
                                {100, at(buy ? 110 : 98), at(buy ? 98 : 110), at(104), 1, T + 60000},
                                {at(104), at(104), at(104), at(104), 1, T + 120000}};
    for (const double fee : {0.0, 8.0})
        for (const bool quick : {true, false}) {
            auto s = settings(fee);
            s.path_order = buy ? NativePathOrder::LowFirst : NativePathOrder::HighFirst;
            s.calculation = NativeCalculationTrigger::EachStopWithFills;
            Listener host;
            NativeExecutionConsumer::bound(host).set_quiet_point_match(quick);
            Work before, after;
            host.calculation = [&](Host& h) {
                if (h.calculations == 1) {
                    before = work(host);
                    auto entry = tx(way);
                    entry.trigger = no::Limit{at(99)};
                    put(h, entry);
                }
                if (h.calculations == 2) {
                    after = work(host);
                    put(h, flat());
                }
            };
            host.after_fills = [&](Host& h) {
                if (h.calculations == 1) CHECK(apply(h, put(h, tx(way, "later"))).resolved_price == at(98));
            };
            start(host, s, bars);
            // The opening, the way to 98 and the closing calculation.
            CHECK(after.walked - before.walked == (quick ? 3 : 5));
            REQUIRE(host.trade_count() == 2);
            const auto first = host.get_trade(0), second = host.get_trade(1);
            CHECK(first.max_runup == 11 - fee && first.max_drawdown == 1 + fee);
            CHECK(second.max_runup == 12 - fee && second.max_drawdown == fee);
        }
}

// A unit is bought at the opening, and the notice of its fill sends another purchase. The bar
// still goes from 100 to 102, to 98 and back. A stop at 102 or a limit at 98 trades there. One
// step farther out it doesn't, and nothing behind the opening is walked. That step is a tick of
// 0.01, or the last bit of a price where levels have no ticks.
void sent_for_the_rest(bool stop, bool reached, bool ticks) {
    const double end = stop ? 102 : 98, out = stop ? 1 : -1;
    const double price = reached ? end : ticks ? end + out * 0.01 : std::nextafter(end, 100 + 100 * out);
    std::array<Kept, 2> kept;
    for (const bool quick : {true, false}) {
        auto s = settings();
        if (ticks) s.price_grid = NativePriceGrid::QuantizeFillsAndTriggers;
        s.path_order = NativePathOrder::HighFirst;
        Listener host;
        NativeExecutionConsumer::bound(host).set_quiet_point_match(quick);
        Work before, after;
        std::vector<double> bought;
        host.calculation = [&](Host& h) {
            if (h.calculations == 1) {
                before = work(host);
                put(h, tx(1));
            }
            if (h.calculations == 2) {
                after = work(host);
                for (const auto& lot : h.lots()) bought.push_back(lot.price);
                put(h, flat());
            }
        };
        host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
            if (fill.request().label != "open") return;
            auto later = tx(1, "later");
            if (stop) later.trigger = no::Stop{price};
            else later.trigger = no::Limit{price};
            put(h, later);
        };
        start(host, s, level(3, 1, 2));
        // The opening, the way to the price that trades and the closing calculation.
        const std::uint64_t walked = reached ? (stop ? 3 : 4) : 2;
        CHECK(after.walked - before.walked == (quick ? walked : 5));
        CHECK(bought == (reached ? std::vector<double>{100, end} : std::vector<double>{100}));
        kept[quick].reads = std::move(host.reads);
        kept[quick].rows = prices(host);
    }
    CHECK(kept[0].reads == kept[1].reads && kept[0].rows == kept[1].rows);
}

// Every bar but the last goes from 100 to 101, to 99 and back. A stop waits ten away, for the
// unit held since the second bar or for a first one. The fifth calculation sends it anew five
// away on the other side of the price. There it is due: the next opening trades it at 100, and
// nothing behind that is walked. Sent back by the same calculation it waits on. The next bar is
// quiet, and the last one goes eleven away and trades it at its own price.
void sent_past_the_price(bool buy, bool held, bool back, bool smaller, bool log) {
    using Fill = std::pair<int, double>; // the calculations in front of it, and its price
    constexpr int bars = 8;
    const double way = buy == held ? -1 : 1; // a bought unit has its stop below, a purchase above
    const double wait = 100 + way * 10, past = 100 - way * 5;
    auto all = level(bars, smaller ? 5 : 1), minutes = level(5 * bars, 1);
    (way > 0 ? all.back().high : all.back().low) = 100 + way * 11;
    minutes[5 * (bars - 1)] = all.back();
    std::vector<Fill> want{back ? Fill{bars - 1, wait} : Fill{5, 100}};
    if (held) want.insert(want.begin(), Fill{1, 100});
    std::array<Kept, 2> kept;
    for (const bool quick : {true, false}) {
        auto s = settings();
        if (!log) s.event_retention = NativeEventRetention::Window;
        if (smaller) with_minutes(s, minutes);
        Listener host;
        NativeExecutionConsumer::bound(host).set_quiet_point_match(quick);
        no::RequestHandle stop;
        std::vector<Fill> fills;
        Work before, after;
        const auto order = [&](double price) {
            auto next = held ? reduce(1, "stop") : tx(way, "stop");
            next.trigger = no::Stop{price};
            return next;
        };
        const auto anew = [&](Host& h, double price) {
            const auto out = h.replace(stop, order(price));
            REQUIRE(out.status == no::ReplaceStatus::Replaced && out.successor);
            stop = *out.successor;
        };
        host.calculation = [&](Host& h) {
            if (h.calculations == 1 && held) put(h, tx(-way));
            if (h.calculations == 2) stop = put(h, order(wait));
            if (h.calculations == 5) {
                before = work(host);
                anew(h, past);
                if (back) anew(h, wait);
            }
            if (h.calculations == 6) after = work(host);
        };
        host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
            fills.emplace_back(h.calculations, fill.resolved_price);
        };
        start(host, s, all);
        CHECK(fills == want);
        // The opening, if something trades there, and the closing calculation.
        const std::uint64_t prices_of_a_bar = smaller ? 20 : 4, walked = quick ? !back : prices_of_a_bar;
        CHECK(after.walked - before.walked == walked + 1);
        CHECK(after.prices - before.prices == prices_of_a_bar - walked);
        kept[quick].reads = std::move(host.reads);
        kept[quick].rows = prices(host);
    }
    CHECK(kept[0].reads.size() == std::size_t(smaller ? 6 * bars : bars) && kept[0].reads == kept[1].reads);
    CHECK(kept[0].rows.empty() != log && kept[0].rows == kept[1].rows);
}

// A trail for one unit starts at 101 and stops ten behind its best price. A unit is bought at
// each opening. Then each bar goes one higher than the one before it, down to 98 and back to
// 100. So behind the opening its trail goes on to the new high, and no stop is ever reached.
// The order machine alone moves the trail. Its row in the journal isn't written again: it has
// the best price of the start to the end.
void a_trail_goes_on() {
    using Trail = std::tuple<bool, double, double, std::uint64_t, double>;
    constexpr int bars = 6;
    std::vector<Bar> all;
    for (int i = 0; i < bars; ++i) all.push_back({100, 102.0 + i, 98, 100, 1, T + int64_t(i) * 60000});
    std::array<std::vector<Trail>, 2> seen;
    for (const bool quick : {true, false}) {
        auto s = settings();
        s.path_order = NativePathOrder::HighFirst;
        Listener host;
        NativeExecutionConsumer::bound(host).set_quiet_point_match(quick);
        std::optional<no::RequestHandle> trail;
        Work before;
        host.calculation = [&](Host& h) {
            const Work now = work(host);
            if (h.calculations == 2) {
                auto exit = reduce(1, "trail");
                exit.trigger = no::Trail{10, 101};
                trail = put(h, exit);
            }
            // The way to the new high is walked as well. Behind it nothing moves the trail.
            if (h.calculations > 3) CHECK(now.walked - before.walked == (quick ? 3 : 5));
            before = now;
            if (h.calculations > 2) {
                const auto state = h.trail_state(*trail);
                REQUIRE(state);
                const double high = 101 + h.calculations;
                CHECK(state->activated && state->best_price == high && state->current_level == high - 10);
                seen[quick].push_back(Trail{state->activated, state->best_price, state->current_level,
                                            state->activation_ordinal, h.trail_best_price()});
                const auto row = NativeExecutionConsumer::bound(h).request_core().hold_live(*trail);
                REQUIRE(row);
                CHECK(std::get<no::TrailTrack>(row->trigger_state).best == 101);
            }
            put(h, tx(1));
        };
        start(host, s, all);
    }
    CHECK(seen[0].size() == bars - 2 && seen[0] == seen[1]);
}

// On a grid of tenths the tick 891 has two numbers. The program buys at an opening of 89.1 and sends a trail as it hears
// of that. The trail starts where the way of this bar begins, at 89.1 as it was sent. The next price is the same, and a
// look counts it as 891 times a tenth, which is larger in the last bit, so that is its best price from then on. Red before
// with the short ways: they passed over that look, and at the end of the bar the run had another digest than one whose
// prices are all walked.
void a_start_with_two_numbers() {
    std::array<std::vector<std::uint64_t>, 2> digests;
    for (const bool quick : {true, false}) {
        auto s = settings();
        s.price_tick = .1;
        s.price_grid = NativePriceGrid::QuantizeFillsAndTriggers;
        s.order_rules.fills_told_at_next_price = true;
        Listener host;
        NativeExecutionConsumer::bound(host).set_quiet_point_match(quick);
        host.notification = [](Host& h, const no::ExecutionAppliedEvent&) {
            auto exit = flat("trail");
            exit.trigger = no::Trail{5, 89.1};
            put(h, exit);
        };
        host.calculation = [&](Host& h) {
            if (h.calculations == 1) put(h, tx(1));
            digests[quick].push_back(h.broker_state_hash());
            digests[quick].push_back(h.native_continuation_hash());
        };
        std::vector<Bar> bars;
        for (int i = 0; i < 6; ++i) bars.push_back({89.1, 89.1, 89.1, 89.1, 1, T + int64_t(i) * 60000});
        start(host, s, bars);
        CHECK(host.trade_count() == 0);
    }
    CHECK(digests[0].size() == 12 && digests[0] == digests[1]);
}

// The same numbers on every machine.
struct Dice {
    std::uint64_t state;
    int operator()(int below) {
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        return static_cast<int>((state >> 33) % static_cast<unsigned>(below));
    }
};

// What a run leaves, and how much of it is about bars that aren't walked and orders that move.
struct Left {
    std::vector<Read> reads;
    std::vector<Row> rows;
    std::vector<std::array<double, 5>> trades; // bought, sold, units, best and worst
    std::vector<std::uint64_t> asked;          // the digest of the last bar wherever it acts
    std::uint64_t digest = 0, quiet = 0;
    int moved = 0, together = 0;
};

// Behind every third bar or so this program trades at once, sends an order, takes one back or
// moves those that it has sent. Each lies up to four away from the price, now and then past it.
// It opens or closes, alone, in a group or behind the fill of another one. A crowd of others
// waits ten to twenty away from the first price, on both sides of it.
template<class Program>
Left moves(std::uint64_t seed, bool quick, int crowd) {
    Dice dice{seed};
    auto s = settings(dice(2));
    s.report_policy = NativeReportPolicy::KernelRecorded;
    if (dice(2)) s.event_retention = NativeEventRetention::Window;
    if (dice(2)) s.price_grid = NativePriceGrid::QuantizeFillsAndTriggers;
    const int parts = dice(2) ? 5 : 1;
    std::vector<Bar> bars, minutes;
    int open = 1000; // tenths
    for (int i = 0; i < 120 * parts; ++i) {
        if (!dice(30)) open += dice(41) - 20;
        const int close = open + dice(9) - 4;
        const double high = (std::max(open, close) + dice(3)) / 10.0;
        const double low = (std::min(open, close) - dice(3)) / 10.0;
        minutes.push_back({open / 10.0, high, low, close / 10.0, 1, T + int64_t(i) * 60000});
        if (i % parts == 0) bars.push_back(minutes.back());
        auto& bar = bars.back();
        bar.high = std::max(bar.high, high);
        bar.low = std::min(bar.low, low);
        bar.close = close / 10.0;
        open = close;
    }
    if (parts > 1) with_minutes(s, std::move(minutes));

    Program host;
    auto& run = NativeExecutionConsumer::bound(host);
    run.set_quiet_point_match(quick);
    Left out;
    struct Sent {
        no::RequestHandle handle;
        no::Request request;
        int kind = 0;
        double way = 0; // it buys, or it sells
    };
    std::vector<Sent> sent;
    host.calculation = [&](Host& h) {
        out.together += NativeExecutionConsumerProbe::goes_by(run);
        for (int i = 0; h.calculations == 1 && i < crowd; ++i) {
            const bool buys = i % 2, stops = i % 4 < 2;
            const double level = 100 + (buys == stops ? 1 : -1) * (10 + i * 10.0 / crowd);
            auto far = tx(buys ? 1 : -1, "far");
            if (stops) far.trigger = no::Stop{level};
            else far.trigger = no::Limit{level};
            h.submit(far);
        }
        if (dice(3)) return;
        out.asked.push_back(h.broker_state_hash());
        const double here = bars[std::size_t(h.calculations) - 1].close;
        const double held = h.physical_position().signed_units;
        const auto fresh = [&] {
            Sent next;
            const bool opens = held == 0 || !dice(3);
            next.way = opens ? (dice(2) ? 1 : -1) : held > 0 ? -1 : 1;
            next.kind = dice(opens ? 3 : 4);
            next.request = opens ? tx(next.way) : dice(2) ? reduce(1) : flat();
            if (!dice(4))
                next.request.group = no::Member{7, 1 + dice(2), dice(2) ? no::GroupEffect::Cancel
                                                                        : no::GroupEffect::Reduce};
            return next;
        };
        const auto price = [&](Sent& order) {
            const int tenths = 1 + dice(40);
            const double away = order.way * (dice(6) ? tenths : -tenths) / 10;
            auto& at = order.request.trigger;
            switch (order.kind) {
            case 0: at = no::Stop{here + away}; break;
            case 1: at = no::Limit{here - away}; break;
            case 2: at = no::StopLimit{here + away, here + away - order.way / 2}; break;
            default: at = no::Trail{tenths / 10.0, here - away / 2};
            }
        };
        switch (dice(sent.empty() ? 2 : 8)) {
        case 0: h.submit(tx(dice(2) ? 1 : -1)); break;
        case 1: {
            auto next = fresh();
            price(next);
            if (!sent.empty() && !dice(4)) next.request.owner = no::WaitForApplied{sent.front().handle};
            const auto placed = h.submit(next.request);
            if (!placed.handle) break;
            next.handle = *placed.handle;
            sent.push_back(next);
            break;
        }
        case 2: {
            const auto gone = sent.begin() + dice(int(sent.size()));
            h.cancel(gone->handle);
            sent.erase(gone);
            break;
        }
        default:
            for (std::size_t i = sent.size(); i--;) {
                if (!dice(3)) continue;
                auto next = dice(4) ? sent[i] : fresh();
                price(next);
                no::ReplaceOptions options;
                options.keep_handle = dice(2) == 1;
                const auto placed = h.replace(sent[i].handle, next.request, options);
                if (placed.successor) {
                    next.handle = *placed.successor;
                    sent[i] = next;
                    ++out.moved;
                } else { // it has ended, or it can't become this one
                    h.cancel(sent[i].handle);
                    sent.erase(sent.begin() + std::ptrdiff_t(i));
                }
            }
        }
    };
    start(host, s, bars);
    out.digest = host.native_continuation_hash();
    out.quiet = run.quiet_points();
    for (int i = 0; i < host.trade_count(); ++i) {
        const auto trade = host.get_trade(i);
        out.trades.push_back({trade.entry_price, trade.exit_price, trade.qty, trade.max_runup,
                              trade.max_drawdown});
    }
    if constexpr (std::is_same_v<Program, Listener>) {
        out.reads = std::move(host.reads);
        out.rows = prices(host);
    }
    return out;
}

// A run whose quiet bars are walked and one whose quiet bars aren't read the same behind each
// bar and leave the same. So does a run in which nobody asks between two calls: there quiet bars
// go by together, also right behind a call.
void random_programs() {
    std::uint64_t quiet = 0;
    std::size_t trades = 0;
    int moved = 0, together = 0;
    for (std::uint64_t seed = 1; seed <= 110; ++seed) {
        const int crowd = seed > 100 ? 100 : 0;
        const auto full = moves<Listener>(seed, false, crowd), quick = moves<Listener>(seed, true, crowd);
        const auto calm = moves<Host>(seed, true, crowd);
        std::size_t equal = 0;
        while (equal < full.reads.size() && equal < quick.reads.size()
               && quick.reads[equal] == full.reads[equal]) ++equal;
        const bool reads = equal == full.reads.size() && equal == quick.reads.size();
        const bool leaves = quick.digest == full.digest && quick.rows == full.rows && quick.trades == full.trades
            && quick.asked == full.asked;
        const bool unasked = calm.digest == full.digest && calm.trades == full.trades && calm.asked == full.asked;
        if (!reads || !leaves || !unasked)
            std::printf(" seed %d: %d of %d readings are equal, the end %s, without questions %s\n", int(seed),
                        int(equal), int(full.reads.size()), leaves ? "too" : "isn't", unasked ? "too" : "it isn't");
        CHECK(reads && leaves && unasked);
        CHECK(full.quiet == 0 && full.together == 0);
        quiet += quick.quiet;
        trades += quick.trades.size();
        moved += quick.moved;
        together += calm.together;
    }
    std::printf("random programs: %d prices without a walk, %d orders moved, %d trades, %d bars together\n",
                int(quiet), moved, int(trades), together);
    CHECK(quiet > 20000 && moved > 300 && trades > 200 && together > 400);
}

// The trades and the curve of a report.
std::vector<double> report_of(const BacktestEngine& engine) {
    struct Held {
        ReportC c{};
        ~Held() { BacktestEngine::free_report(&c); }
    } held;
    engine.fill_report(&held.c);
    const auto& r = held.c;
    std::vector<double> out{double(r.trades_len), double(r.equity_curve_len), r.net_profit};
    for (int i = 0; i < r.trades_len; ++i) {
        const auto& t = r.trades[i];
        out.insert(out.end(), {double(t.entry_time), double(t.exit_time), t.entry_price, t.exit_price, t.pnl,
                               t.qty, t.max_runup, t.max_drawdown, double(t.entry_bar_index),
                               double(t.exit_bar_index)});
    }
    for (std::int64_t i = 0; i < r.equity_curve_len; ++i)
        out.insert(out.end(), {double(r.equity_curve[i].time_ms), r.equity_curve[i].equity,
                               r.equity_curve[i].open_profit});
    return out;
}

// What a run with two such closes leaves.
struct Closed {
    std::vector<double> report;
    std::uint64_t digest = 0;
};

// Two closes of one call meet the lot at the next opening. Batches have their turn "the lowest number
// first" (native_order.hpp). The second close names batch 1, and the batch of the first one has the
// number of its call. So the program is told of the second one first. The ninth bar comes to the first.
template<class Program>
Closed closes_of_two_batches(bool quick) {
    Program host;
    auto& run = NativeExecutionConsumer::bound(host);
    run.set_quiet_point_match(quick);
    no::RequestHandle target, stop;
    host.beginning = [](Host& h) { h.native_acknowledge_events(0); }; // it reads them at the end
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(1));
        if (h.calculations != 5) return;
        CHECK(NativeExecutionConsumerProbe::goes_by(run) == (std::is_same_v<Program, Host>));
        auto above = reduce(1, "target"), below = reduce(1, "stop");
        above.trigger = no::Limit{120};
        below.trigger = no::Stop{80};
        below.batch = 1;
        target = put(h, above);
        stop = put(h, below);
    };
    auto s = settings();
    s.event_retention = NativeEventRetention::Window;
    s.report_policy = NativeReportPolicy::KernelRecorded;
    auto bars = level(10, 1);
    bars[8].high = 120;
    start(host, s, bars);
    const auto met = events<no::CloseBoundEvent>(host);
    REQUIRE(met.size() == 2);
    CHECK(met[0].definition->handle == stop && met[1].definition->handle == target);
    REQUIRE(host.trade_count() == 1);
    CHECK(host.get_trade(0).exit_price == 120);
    return {report_of(host), host.native_continuation_hash()};
}

// It is the same where each price of that bar is walked, where quiet prices aren't, and where quiet
// bars go by together.
void two_batches_three_ways() {
    const auto walked = closes_of_two_batches<Listener>(false);
    const auto kept = closes_of_two_batches<Listener>(true), together = closes_of_two_batches<Host>(true);
    CHECK(walked.report.size() == 3 + 10 + 3 * 10); // one trade and ten bars
    CHECK(kept.report == walked.report && kept.digest == walked.digest);
    CHECK(together.report == walked.report && together.digest == walked.digest);
}

// A close at 120 waits while nothing is held, and the same call buys two units at once. So the close has a
// lot from the next opening on, and there it begins. A trail is sent one bar later. Then the first one
// becomes a trail as well, under its handle, and keeps its turn ahead of the other
// (NativeOrderRules::trail_meets_at_best). Both stops go along to the high of the fourth bar, 110, and on
// the way down they trade at one price. They name one batch, for of two batches the lower number would go
// first, whichever began first. The names of the closes, in the order of the trades.
template<class Program>
std::vector<std::string> trail_that_began_first(bool quick) {
    Program host;
    NativeExecutionConsumer::bound(host).set_quiet_point_match(quick);
    no::RequestHandle first;
    const auto trail = [](const char* label) {
        auto exit = reduce(1, label);
        exit.trigger = no::Trail{5};
        exit.batch = 1;
        return exit;
    };
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            auto above = reduce(1, "first");
            above.trigger = no::Limit{120};
            first = put(h, above);
            apply(h, put(h, tx(2)));
        }
        if (h.calculations == 2) put(h, trail("second"));
        if (h.calculations == 3) {
            no::ReplaceOptions same_order;
            same_order.keep_handle = true;
            REQUIRE(h.replace(first, trail("first"), same_order).status == no::ReplaceStatus::Replaced);
        }
    };
    auto s = settings();
    s.event_retention = NativeEventRetention::Window;
    s.order_rules.trail_meets_at_best = true;
    auto bars = level(5, 1);
    bars[3].high = 110;
    start(host, s, bars);
    std::vector<std::string> closes;
    for (int i = 0; i < host.trade_count(); ++i) {
        CHECK(host.get_trade(i).exit_price == 105);
        closes.push_back(host.get_trade(i).exit_id);
    }
    return closes;
}

// Also where the second bar, on which the first close meets its lot, goes by as a quiet one.
void first_trail_three_ways() {
    const std::vector<std::string> want{"first", "second"};
    CHECK(trail_that_began_first<Listener>(false) == want);
    CHECK(trail_that_began_first<Listener>(true) == want);
    CHECK(trail_that_began_first<Host>(true) == want);
}

// A trail on a roster runs five behind, its best price is 100, and its first lot has gone with bar 1. A second lot
// goes at 110 before the trail looks there. It comes at the close of bar 2 and goes at the opening of bar 3, where
// trails look behind the orders. Or it comes with the closing calculation of bar 3 and goes in the round behind it:
// the way has shown its last price by then, and the next one comes with bar 4. "While none of its lots is held no
// price counts" (docs/order-machine.md, "Trails"). So a third lot, bought at the close of bar 4 at 106, finds the
// best price at 100. 106 lifts it, the stop stands at 101, and the fall to 104 leaves the lot alone. Red before where
// the bar ahead went by quietly: the trail had taken the 110 for its best price, and the lot was sold at 105. On the
// close it did so on every way, if the program hears of its fills at the bar's next price (`later`).
// At a high it is the other way round. A stop buys the second lot at 108 on the way up, and its target sells it at 110.
// It was held up to there, so that price counts: "The first one that does is that of the next order that has its turn
// farther on that way" (docs/pages/native-engine.md, "Cohorts"). The third lot is sold at 105. Red before if the
// program hears later and the trails look behind the orders.
enum class Goes { at_an_opening, on_the_close, at_a_high };
template<class Program>
void a_lot_that_goes(Goes goes, bool quick, bool later = false) {
    // The trail takes all that is held of its roster.
    struct Sized : Program {
        no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
            auto terms = Program::resolve_execution_terms(facts);
            if (std::holds_alternative<no::BindCohort>(facts.definition->request.owner))
                terms.units = facts.scope_exposure_units;
            return terms;
        }
    } host;
    NativeExecutionConsumer::bound(host).set_quiet_point_match(quick);
    no::CohortHandle roster;
    const auto joins = [&roster](Host& h, const char* label) {
        const auto member = put(h, tx(1, label));
        h.cohort_add(roster, member);
        apply(h, member);
    };
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            roster = h.cohort_open();
            joins(h, "first");
            no::Request trail{no::HostSized{no::HostSizedKind::Close, std::nullopt}, "trail", ""};
            trail.owner = no::BindCohort{roster};
            trail.trigger = no::Trail{5};
            put(h, trail);
        }
        if (h.calculations == 2) apply(h, put(h, reduce(1, "out")));
        if (h.calculations == 3 && goes == Goes::at_a_high) {
            auto second = tx(1, "second");
            second.trigger = no::Stop{108};
            const auto member = put(h, second);
            h.cohort_add(roster, member);
            no::Request target{no::Reduce{no::OwnerOpenedUnits{}}, "target", ""};
            target.owner = no::WaitForApplied{member};
            target.trigger = no::Limit{110};
            put(h, target);
        } else if (h.calculations == (goes == Goes::on_the_close ? 4 : 3)) {
            joins(h, "second");
            put(h, reduce(1, "out"));
        }
        if (h.calculations == 5) joins(h, "third");
    };
    auto s = settings();
    s.event_retention = NativeEventRetention::Window;
    s.order_rules.trail_meets_at_best = goes != Goes::on_the_close;
    s.order_rules.priced_orders_on_close = goes == Goes::on_the_close;
    s.order_rules.fills_told_at_next_price = later;
    if (goes == Goes::on_the_close) s.close_execution = NativeCloseExecution::AfterCalculation;
    const bool high = goes == Goes::at_a_high;
    const double opens = high ? 100 : 110;
    const std::vector<Bar> bars{{100, 100, 100, 100, 1, T}, {100, 100, 100, 100, 1, T + 60000},
                                {100, 100, 100, 100, 1, T + 120000}, {opens, 110, opens, 110, 1, T + 180000},
                                {106, 106, 106, 106, 1, T + 240000}, {106, 106, 104, 104, 1, T + 300000},
                                {104, 104, 104, 104, 1, T + 360000}};
    start(host, s, bars);
    REQUIRE(host.trade_count() == (high ? 3 : 2));
    CHECK(host.get_trade(0).exit_price == 100 && host.get_trade(1).exit_price == 110);
    CHECK(host.physical_position().signed_units == (high ? 0 : 1));
    if (high) CHECK(host.get_trade(2).exit_price == 105);
}
} // namespace

int main() {
    for (const int bars : {100, 400})
        for (const bool smaller : {false, true}) {
            test("an order waits", [&] { visits(bars, smaller, Orders::waiting); });
            test("a lot is held", [&] { visits(bars, smaller, Orders::held); });
            test("a lot is held, its exits sent anew", [&] { visits(bars, smaller, Orders::resent); });
        }
    for (const bool buy : {true, false})
        for (const bool smaller : {false, true}) {
            for (const bool resent : {false, true}) {
                test("a lot never at a loss", [&] { lot({buy, true, smaller, resent}); });
                test("a lot once at a loss", [&] { lot({buy, false, smaller, resent}); });
                test("a stop for a roster without a lot", [&] {
                    Play play{buy, true, smaller, resent};
                    play.roster = Roster::without_a_lot;
                    lot(play);
                });
            }
            for (const Roster roster : {Roster::stop, Roster::trail})
                test(roster == Roster::stop ? "a stop for a roster" : "a trail for a roster", [&] {
                    Play play{buy, true, smaller};
                    play.roster = roster;
                    lot(play);
                });
        }
    test("each corner a print", samples);
    test("a sum that is no number", a_sum_that_is_no_number);
    for (const Path path : {Path::bar, Path::minutes, Path::prints}) {
        test("bought at an opening", [&] { rest(Entry::opening, path); });
        test("bought on a way", [&] { rest(Entry::way, path); });
        test("exits answer the fill", [&] { rest(Entry::answered, path); });
    }
    test("exits answer a fill told later", [] { rest(Entry::answered, Path::minutes, true); });
    for (const bool buy : {true, false})
        test("a unit bought where the rest begins", [&] { bought_where_the_rest_begins(buy); });
    for (const bool stop : {true, false})
        for (const bool reached : {true, false})
            for (const bool ticks : {true, false})
                test("a purchase for the rest of the bar", [&] { sent_for_the_rest(stop, reached, ticks); });
    for (const bool buy : {true, false})
        for (const bool held : {true, false})
            for (const bool back : {true, false})
                for (const bool smaller : {false, true})
                    for (const bool log : {true, false})
                        test("a stop sent past the price", [&] {
                            sent_past_the_price(buy, held, back, smaller, log);
                        });
    test("a trail goes on behind the opening", a_trail_goes_on);
    test("a start with two numbers", a_start_with_two_numbers);
    test("closes of two batches", two_batches_three_ways);
    test("the trail that began first", first_trail_three_ways);
    test("a lot that goes at an opening, every price walked",
         [] { a_lot_that_goes<Listener>(Goes::at_an_opening, false); });
    test("a lot that goes at an opening, quiet prices", [] { a_lot_that_goes<Listener>(Goes::at_an_opening, true); });
    test("a lot that goes at an opening, quiet bars", [] { a_lot_that_goes<Host>(Goes::at_an_opening, true); });
    test("a lot that goes on the close, every price walked",
         [] { a_lot_that_goes<Listener>(Goes::on_the_close, false); });
    test("a lot that goes on the close, quiet prices", [] { a_lot_that_goes<Listener>(Goes::on_the_close, true); });
    test("a lot that goes on the close, quiet bars", [] { a_lot_that_goes<Host>(Goes::on_the_close, true); });
    test("a lot that goes on the close and is told later, every price walked",
         [] { a_lot_that_goes<Listener>(Goes::on_the_close, false, true); });
    test("a lot that goes on the close and is told later, quiet prices",
         [] { a_lot_that_goes<Listener>(Goes::on_the_close, true, true); });
    test("a lot that goes on the close and is told later, quiet bars",
         [] { a_lot_that_goes<Host>(Goes::on_the_close, true, true); });
    for (const bool later : {false, true}) {
        const char* const name = later ? "a lot that goes at a high and is told later" : "a lot that goes at a high";
        test(name, [&] { a_lot_that_goes<Listener>(Goes::at_a_high, false, later); });
        test(name, [&] { a_lot_that_goes<Listener>(Goes::at_a_high, true, later); });
        test(name, [&] { a_lot_that_goes<Host>(Goes::at_a_high, true, later); });
    }
    test("random programs", random_programs);
    return failures ? 1 : 0;
}
