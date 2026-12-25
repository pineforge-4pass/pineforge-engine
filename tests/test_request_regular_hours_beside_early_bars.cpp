#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A share's chart with early and late bars, from 04:00 to 20:00. Recorded on TradingView, on 15
// minutes, from August to December 2026: a requested day, several days, a week or a month hold the
// regular hours alone. They open at 09:30 and end with the last late bar, at 20:00, or at 17:00 on
// the short 27 November behind a holiday. Without lookahead they show on that bar, the one of 19:45
// or of 16:45, and with lookahead from the bar of 09:30 on, not from the first early one. The days
// are counted from 1 January on. So the pairs were 11 and 12, 13 and 16, 17 and 18, 19 and 20, 23
// and 24, 25 and 27 November, 30 November and 1 December, and the threes 11 to 13, 16 to 18, 19 to
// 23, 24 to 27 November and 30 November to 2 December. "Pine groups [...] months from January"
// (docs/pages/upgrading-2.0.md), so November and December are one bar of two months. It isn't over
// on 14 December, where the bars end.
//
// On 60 and on 240 minutes the regular hours open inside a chart bar. "A chart bar counts as soon
// as it trades in these hours", and "a period that opens inside a chart bar [...] is read from the
// next chart bar on" (docs/pages/mtf.md).
//
// "A request inside the expression of another one runs as on a chart of the outer timeframe"
// (docs/pages/mtf.md). A chart of a day holds the early and the late bars, and so does a day that is
// asked for on it. But inside a request of 15, 60 or 240 minutes there each of these requests shows
// what it shows on a chart of that many minutes, bar by bar.
//
// A listed day off can trade all the same: "What trades in them on a listed day off belongs to the
// next trading day, which opens there" (docs/pages/mtf.md). Here it does on a Tuesday that begins a
// month and on a Monday that begins a week, both until 17:00. The run learns of them by single dates
// or by the list of all trading days.
//
// A Saturday can trade as well, and the regular hours are those of Monday to Friday, with these days in
// their text or without them. "List the date with its hours in `session_corrections`, and it is a
// trading day for good", or put it on the list of all trading days. Then "the other word", here
// "regular", "ends as much earlier or later as the chart does" (docs/pages/mtf.md). The one here trades
// until 17:00 instead of 20:00, so its regular hours last from 09:30 to 13:00, and it is a day like the
// others for each of these requests.
//
// A run that isn't told the regular hours doesn't know them: every bar counts there, from the first
// early one on. The prices, the volumes, these two days off and the Saturday are made up.
//
// Some feeds have one more bar at 20:00, the print of the last price. A day, a week and a month "still
// ends with the last late bar" (docs/pages/mtf.md), so all of them end with this one, the week not one
// bar ahead of its Friday.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int first_early = 240, regular_open = 570, regular_close = 960, last_late = 1200;
constexpr int short_close = 780, short_late = 1020;  // of 27 November
constexpr int behind_utc = 300;                      // New York from 1 November 2026 on
constexpr int counted_before = 209;                  // the trading dates of 2026 before 2 November

// The volumes of a row in the regular hours, before them and behind them. A sum of them tells how
// many rows of each kind it has.
constexpr double inside = 1, early = 10'000, late = 100'000'000;
std::string told(double volume) {
    const auto all = static_cast<long long>(volume);
    return std::to_string(all % 10'000) + '+' + std::to_string(all / 10'000 % 10'000) + '+'
        + std::to_string(all / 100'000'000);
}

// Days since 1970-01-01, and the place of such a day in its week: Monday is 1.
constexpr Stamp on(int year, int month, int date) {
    return native_calendar::native_civil_days(year, month, date);
}
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7) + 1; }
constexpr Stamp holiday = on(2026, 11, 26), short_day = on(2026, 11, 27);
constexpr Stamp instant(Stamp date, int at) { return (date * 1440 + at + behind_utc) * minute; }

// The two days off that trade, and whether a run is told of them.
constexpr Stamp off_first = on(2026, 12, 1), off_second = on(2026, 12, 7);
enum class Off { none, by_dates, by_list };
constexpr bool trades_off(Off off, Stamp date) {
    return off != Off::none && (date == off_first || date == off_second);
}
// Where the trading of a date begins: on the day off right before it, if that one trades.
constexpr Stamp begins_on(Off off, Stamp date) { return trades_off(off, date - 1) ? date - 1 : date; }

// The Saturday that trades, and how a run is told of it.
constexpr Stamp saturday = on(2026, 12, 5);
enum class Extra { none, by_hours, by_list };
constexpr bool has_trading(Extra extra, Stamp date) {
    return weekday(date) <= 5 || (extra != Extra::none && date == saturday);
}
constexpr bool ends_early(Stamp date) { return date == short_day || date == saturday; }

// A request stands in the script, or the script makes it while it runs, by itself or inside a
// request of the chart's own bars.
enum class Way { written, made, inside };
// Or that chart is one of a day, and the request around them is one of minutes there, written in the
// script or made while it runs.
enum class Around { chart, written, made };
struct Ask {
    std::string timeframe;
    Way way;
    bool ahead, gaps;
};
std::string words(const Ask& ask) {
    static const char* const ways[] = {", written in the script", ", made while it runs", ", inside a request"};
    return ask.timeframe + ways[static_cast<int>(ask.way)] + (ask.ahead ? ", lookahead" : "")
        + (ask.gaps ? ", gaps" : "");
}

// What a request shows: its bar with the opening, and time_close. All of it 0 where that is na.
struct Shown {
    Bar bar{};
    Stamp ended = 0;
};
bool same(const Shown& a, const Shown& b) {
    return a.bar.timestamp == b.bar.timestamp && a.ended == b.ended && a.bar.open == b.bar.open
        && a.bar.high == b.bar.high && a.bar.low == b.bar.low && a.bar.close == b.bar.close
        && a.bar.volume == b.bar.volume;
}
std::string spell(Stamp ms) {
    const Stamp local = ms / minute - behind_utc;
    const auto date = native_calendar::native_civil_date(local / 1440);
    const auto two = [](Stamp n) { return (n < 10 ? "0" : "") + std::to_string(n); };
    return two(date.month) + '-' + two(date.day) + ' ' + two(local % 1440 / 60) + ':' + two(local % 60);
}
std::string words(const Shown& shown) {
    if (!shown.bar.timestamp) return "nothing";
    std::string prices;
    for (const double price : {shown.bar.open, shown.bar.high, shown.bar.low, shown.bar.close})
        prices += ' ' + std::to_string(static_cast<long long>(price));
    return spell(shown.bar.timestamp) + " to " + spell(shown.ended) + ", prices" + prices
        + ", rows regular+early+late " + told(shown.bar.volume);
}

struct Chart;

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    const Ask& ask;
    const Chart& chart;
    Shown value;

    Made(source::PineRuntimeSecurityCursor made, const Ask& asked, const Chart& on_chart)
        : cursor(std::move(made)), ask(asked), chart(on_chart) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override;
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

// Keeps what each request shows on each chart bar, or on each bar of the request around it.
struct Chart final : source::PineStrategyHost {
    const std::vector<Ask>& asks;
    const std::string own_timeframe;  // of these bars
    const Around around;
    std::vector<std::size_t> written;  // their places in the list
    std::vector<Shown> shown;
    std::vector<std::pair<Stamp, std::vector<Shown>>> reads;  // with that bar's time

    Chart(const std::vector<Ask>& list, const std::string& timeframe, Around place)
        : asks(list), own_timeframe(timeframe), around(place), shown(list.size()) {
        if (std::any_of(asks.begin(), asks.end(), [](const Ask& ask) { return ask.way != Way::written; }))
            runtime_contexts().enable_history();
    }
    Shown seen(const Bar& bar) const { return {bar, time_close()}; }
    void ask_anew(std::size_t i) {
        const Ask& ask = asks[i];
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({100 + i, ask.timeframe, service.active_context()}, [&] {
            return std::make_unique<Made>(
                make_runtime_security_cursor(ask.timeframe, ask.ahead, ask.gaps, false), ask, *this);
        });
        service.advance(handle, runtime_security_frontier());
        shown[i] = dynamic_cast<Made&>(service.published(handle)).value;
    }
    void ask_inside(std::size_t i, const Bar& bar, bool complete) {
        ask_anew(i);
        if (around == Around::chart || !complete) return;
        auto read = std::find_if(reads.rbegin(), reads.rend(),
                                 [&](const auto& one) { return one.first == bar.timestamp; });
        if (read == reads.rend()) {
            reads.emplace_back(bar.timestamp, shown);
            read = reads.rbegin();
        }
        read->second[i] = shown[i];
    }
    void make_around(std::size_t i);
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        written.clear();
        for (std::size_t i = 0; i < asks.size(); ++i) {
            const Ask& ask = asks[i];
            if (ask.way == Way::made || around == Around::made) continue;
            const int id = static_cast<int>(written.size());
            if (ask.way == Way::written) register_security_eval(id, ask.timeframe, input_tf_, ask.ahead, ask.gaps);
            else register_security_eval(id, own_timeframe, input_tf_, false, false);
            written.push_back(i);
        }
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto i = written[static_cast<std::size_t>(id)];
        if (asks[i].way == Way::inside) ask_inside(i, bar, complete);
        else if (complete || asks[i].ahead) shown[i] = seen(bar);
    }
    void clear_security(int id) override {
        const auto i = written[static_cast<std::size_t>(id)];
        if (asks[i].way == Way::written) shown[i] = {};
    }
    void on_source_bar(const Bar& bar) override {
        for (std::size_t i = 0; i < asks.size(); ++i) {
            if (around == Around::made) make_around(i);
            else if (asks[i].way == Way::made) ask_anew(i);
        }
        if (around == Around::chart) reads.emplace_back(bar.timestamp, shown);
    }
};

void Made::consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) {
    cursor.feed(event, [&](const Bar& bar, bool complete) { if (complete || ask.ahead) value = chart.seen(bar); },
                [&] { if (ask.gaps) value = {}; });
}

// The same for the request of minutes around it.
struct Outer final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Chart& chart;
    const std::size_t ask;

    Outer(source::PineRuntimeSecurityCursor made, Chart& on_chart, std::size_t asked)
        : cursor(std::move(made)), chart(on_chart), ask(asked) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            const source::PineRuntimeSecurityScope body(chart, cursor);
            chart.ask_inside(ask, bar, complete);
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

void Chart::make_around(std::size_t i) {
    auto& service = runtime_contexts();
    const auto handle = service.get_or_create({1000 + i, own_timeframe, service.active_context()}, [&] {
        return std::make_unique<Outer>(make_runtime_security_cursor(own_timeframe, false, false, false), *this, i);
    });
    service.advance(handle, runtime_security_frontier());
}

struct Row {
    Stamp date;   // the trading date that it belongs to
    bool counts;  // it trades in the regular hours
    Bar bar;
};

struct Market {
    std::vector<Stamp> calendar;  // the trading dates of November and December
    std::vector<Row> rows;        // from Monday, 2 November, to Monday, 14 December
    struct ChartBar {
        Stamp opened;
        std::size_t last_row;
    };
    std::vector<ChartBar> bars;
};

// With `print` each usual day has one more row at 20:00.
Market market_of(int width, int chart, Off off, bool print, Extra extra) {
    Market market;
    for (Stamp date = on(2026, 11, 2); date <= on(2026, 12, 31); ++date)
        if (has_trading(extra, date) && date != holiday && date != on(2026, 12, 25) && !trades_off(off, date))
            market.calendar.push_back(date);
    for (const Stamp date : market.calendar) {
        if (date > on(2026, 12, 14)) break;
        for (Stamp day = begins_on(off, date); day <= date; ++day) {
            // The day off keeps its usual hours, and its trading ends as on the short day.
            const int close = ends_early(date) ? short_close : regular_close;
            const int ends = ends_early(date) || day < date ? short_late : last_late;
            for (int at = first_early; at < ends + (print && ends == last_late ? width : 0); at += width) {
                // The prices grow, so the first row gives open and low, the last one high and close.
                const double price = static_cast<double>(market.rows.size() + 1);
                const bool before = at + width <= regular_open, behind = at >= close;
                market.rows.push_back({date, !before && !behind,
                    {price, price, price, price, before ? early : behind ? late : inside, instant(day, at)}});
                const Stamp opened = instant(day, first_early + (at - first_early) / chart * chart);
                if (market.bars.empty() || market.bars.back().opened != opened) market.bars.push_back({opened, 0});
                market.bars.back().last_row = market.rows.size() - 1;
            }
        }
    }
    return market;
}

// How many days a timeframe counts. The first of them began on 1 January.
int counted_days(const std::string& timeframe) {
    return timeframe.size() == 2 && timeframe[1] == 'D' ? timeframe[0] - '0' : 1;
}

// Names the period that holds the n-th date from 2 November on.
Stamp period(const std::string& timeframe, const std::vector<Stamp>& calendar, std::size_t n) {
    const Stamp date = calendar[n];
    if (timeframe == "W") return date - weekday(date);
    if (timeframe == "M") return native_calendar::native_civil_date(date).month;
    if (timeframe == "2M") return (native_calendar::native_civil_date(date).month - 1) / 2;
    return (counted_before + static_cast<Stamp>(n)) / counted_days(timeframe);
}

// What each chart bar shows of the request, compared from the bar `begins` on: where the data begin
// inside a count of days, from the first whole one on.
struct Expected {
    std::vector<Shown> shown;
    std::size_t begins = 0;
};
Expected expected(const Market& market, const Ask& ask, bool told_hours, Off off) {
    const auto& calendar = market.calendar;
    const Stamp last_date = market.rows.back().date;
    Expected want{std::vector<Shown>(market.bars.size())};
    bool cut = counted_before % counted_days(ask.timeframe) != 0;
    for (std::size_t first = 0, next = 0; first < calendar.size() && calendar[first] <= last_date; first = next) {
        const Stamp name = period(ask.timeframe, calendar, first);
        while (next < calendar.size() && period(ask.timeframe, calendar, next) == name) ++next;
        const Stamp last = calendar[next - 1];
        Shown value;
        std::size_t newest = 0;  // the last row of the period, whether it counts or not
        for (std::size_t i = 0; i < market.rows.size(); ++i) {
            const Row& row = market.rows[i];
            if (row.date < calendar[first] || row.date > last) continue;
            newest = i;
            if (told_hours && !row.counts) continue;
            if (!value.bar.timestamp) value.bar = row.bar;
            else value.bar.volume += row.bar.volume;
            value.bar.high = value.bar.close = row.bar.close;
        }
        value.bar.timestamp = instant(begins_on(off, calendar[first]), told_hours ? regular_open : first_early);
        value.ended = instant(last, ends_early(last) ? short_late : last_late);
        const auto from = std::find_if(market.bars.begin(), market.bars.end(), [&](const Market::ChartBar& bar) {
            return ask.ahead ? bar.opened >= value.bar.timestamp : bar.last_row >= newest;
        }) - market.bars.begin();
        const bool over = last <= last_date;
        if (first == 0 && cut) continue;
        if (std::exchange(cut, false)) want.begins = static_cast<std::size_t>(from);
        if ((!ask.ahead && !over) || static_cast<std::size_t>(from) == market.bars.size()) break;
        std::fill(want.shown.begin() + from, ask.gaps ? want.shown.begin() + from + 1 : want.shown.end(), value);
    }
    return want;
}

struct Case {
    int width, chart;  // of a row and of a chart bar, in minutes
    bool told_hours = true;
    std::size_t known = 0;  // of a live run: how many rows are there when it begins
    Off off = Off::none;
    int stamped = -1;  // the minute at which the exchange's own daily bars are stamped, if it has any
    bool print = false;
    Around around = Around::chart;
    Extra extra = Extra::none;
};

// The exchange's own daily bars begin two dates before the rows, when New York was an hour nearer. On
// the dates of the rows they have the prices and the volumes of the regular hours.
constexpr Stamp two_before = on(2026, 10, 29), one_before = on(2026, 10, 30);
std::vector<Bar> own_days(const Market& market, int stamped) {
    std::vector<Bar> days;
    for (const Stamp date : {two_before, one_before}) {
        const double price = date == one_before ? 6000 : 5000;
        days.push_back({price, price, price, price, inside, instant(date, stamped) - 60 * minute});
    }
    Stamp date = one_before;
    for (const Row& row : market.rows) {
        if (!row.counts) continue;
        if (row.date != date) {
            date = row.date;
            days.push_back(row.bar);
            days.back().timestamp = instant(date, stamped);
            continue;
        }
        days.back().high = days.back().close = row.bar.close;
        days.back().volume += row.bar.volume;
    }
    return days;
}

// All trading dates of 2026 behind the last one before them: a list that begins inside a year
// doesn't say which of its dates is the first of that year, so it counts no several days in it. A
// date that a day off opens begins there.
SessionDates list_of(const std::vector<Stamp>& holidays, Off off, Extra extra) {
    SessionDates list;
    for (Stamp date = on(2025, 12, 31); date <= on(2026, 12, 31); ++date) {
        if (!has_trading(extra, date) || trades_off(off, date)
            || std::find(holidays.begin(), holidays.end(), date) != holidays.end()) continue;
        // New York is an hour nearer from 8 March to 1 November.
        const Stamp summer = date >= on(2026, 3, 8) && date < on(2026, 11, 1) ? 60 * minute : 0;
        list.emplace_back(instant(begins_on(off, date), first_early) - summer,
                          instant(date, ends_early(date) ? short_late : last_late) - summer);
    }
    return list;
}

bool check(const Case& c, const std::vector<Ask>& asks) {
    const Market market = market_of(c.width, c.chart, c.off, c.print, c.extra);
    const bool by_list = c.off == Off::by_list || c.extra == Extra::by_list;
    const std::string rows_tf = std::to_string(c.width), bars_tf = std::to_string(c.chart);
    const std::string chart_tf = c.around == Around::chart ? bars_tf : "1D";
    Chart host(asks, bars_tf, c.around);
    host.set_syminfo_type("stock");
    host.set_syminfo_timezone("America/New_York");
    host.set_syminfo_session("0400-2000");
    bool played = host.set_syminfo_string("session_kind", "extended")
        && host.set_syminfo_string("extended_hours", "0400-2000")
        && (!c.told_hours || host.set_syminfo_string("regular_hours", c.extra == Extra::by_hours ? "0930-1600:23456"
                                                                                                  : "0930-1600"));
    std::vector<Stamp> holidays{on(2026, 1, 1), on(2026, 1, 19), on(2026, 2, 16), on(2026, 4, 3), on(2026, 5, 25),
                                on(2026, 6, 19), on(2026, 7, 3), on(2026, 9, 7), holiday, on(2026, 12, 25)};
    if (by_list) {
        played = played && host.set_symbol_calendar(list_of(holidays, c.off, c.extra));
    } else {
        if (c.off == Off::by_dates) holidays.insert(holidays.end(), {off_first, off_second});
        for (const Stamp date : holidays) {
            const auto civil = native_calendar::native_civil_date(date);
            const int listed = static_cast<int>(civil.year) * 10000 + civil.month * 100 + civil.day;
            played = played && host.add_session_holiday(listed);
        }
        played = played && host.add_session_correction(20261127, "0400-1700")
            && (c.extra == Extra::none || host.add_session_correction(20261205, "0400-1700"));
    }
    std::vector<Bar> rows, days;
    for (const Row& row : market.rows) rows.push_back(row.bar);
    if (c.stamped >= 0) {
        days = own_days(market, c.stamped);
        // Those from before the rows count from the stated start on (security_range_start_ms in pineforge.h).
        host.set_syminfo_metadata("security_range_start_ms", static_cast<double>(two_before * 1440 * minute));
        played = played && host.set_native_security_feed("D", days.data(), static_cast<int>(days.size()));
    }
    if (played && c.known) {
        played = host.stream_begin(rows.data(), static_cast<int>(c.known), rows_tf, chart_tf);
        for (auto i = c.known; played && i < rows.size(); ++i) {
            // The list doesn't tell a live run when the market was closed: the feed says it
            // (docs/pages/streaming.md).
            if (by_list && rows[i].timestamp - rows[i - 1].timestamp > c.width * minute)
                played = host.stream_advance_time(rows[i].timestamp);
            played = played && host.stream_push_bar(rows[i]);
        }
        played = played && host.stream_end(false);
    } else if (played) {
        host.run(rows.data(), static_cast<int>(rows.size()), rows_tf, chart_tf);
    }

    const std::string name = "chart " + chart_tf + " of rows of " + rows_tf + " minutes"
        + (c.around == Around::chart ? "" : ", inside " + bars_tf + " minutes")
        + (c.around == Around::made ? " made while it runs" : "")
        + (c.told_hours ? "" : ", not told the regular hours") + (c.print ? ", a bar at 20:00" : "")
        + (c.off == Off::by_dates ? ", days off that trade" : c.off == Off::by_list ? ", the same by a list" : "")
        + (c.extra == Extra::none ? "" : by_list ? ", a Saturday on the list" : ", a Saturday with hours of its own")
        + (c.stamped < 0 ? "" : ", daily bars stamped at minute " + std::to_string(c.stamped))
        + (c.known ? ", live from row " + std::to_string(c.known) + " on" : "") + (asks.size() == 1 ? ", alone" : "");
    // A live run can end before it calculates its last chart bar.
    bool whole = host.reads.size() == market.bars.size() || (c.known && host.reads.size() + 1 == market.bars.size());
    for (std::size_t i = 0; whole && i < host.reads.size(); ++i) whole = host.reads[i].first == market.bars[i].opened;
    if (!played || host.last_run_status() || !host.last_error().empty() || !whole) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << market.bars.size()
                  << " chart bars without an error, got " << host.reads.size() << ", status " << host.last_run_status()
                  << ", error '" << host.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t request = 0; request < asks.size(); ++request) {
        auto want = expected(market, asks[request], c.told_hours, c.off);
        if (c.stamped >= 0) {
            // Until the first day of the rows shows, the last one before them does.
            const Bar before{6000, 6000, 6000, 6000, inside, instant(one_before, regular_open) - 60 * minute};
            const Shown last{before, instant(one_before, last_late) - 60 * minute};
            for (std::size_t i = 0; i < want.shown.size() && !want.shown[i].bar.timestamp; ++i) want.shown[i] = last;
        }
        for (auto i = want.begins; i < host.reads.size(); ++i) {
            const Shown& got = host.reads[i].second[request];
            // With lookahead a live run shows a bar as far as it has come. Only its opening stands.
            const bool right = c.known && asks[request].ahead
                ? got.bar.timestamp == want.shown[i].bar.timestamp : same(got, want.shown[i]);
            if (right) continue;
            std::cerr << "FAIL [" << name << "] " << words(asks[request]) << ", chart bar "
                      << spell(market.bars[i].opened) << ": expected " << words(want.shown[i]) << "; got "
                      << words(got) << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    std::vector<Ask> asks;
    for (const char* timeframe : {"D", "2D", "3D", "W", "M", "2M"}) {
        for (const Way way : {Way::written, Way::made, Way::inside})
            for (const bool ahead : {false, true})
                for (const bool gaps : {false, true}) asks.push_back({timeframe, way, ahead, gaps});
        // Alone it could be a series of the engine itself, which knows nothing of this rule.
        ok &= check({15, 15}, {{timeframe, Way::written, false, false}});
    }
    // One bar of 960 minutes holds the regular hours whole.
    for (const Case& c : {Case{15, 15}, Case{15, 60}, Case{15, 240}, Case{60, 60}, Case{240, 240}, Case{960, 960}})
        ok &= check(c, asks);
    // On Friday, 20 November, row 904 opens at 06:00, row 924 at 11:00 and row 954 at 18:30.
    for (const std::size_t known : {904, 924, 954})
        for (const int chart : {15, 60}) ok &= check({15, chart, true, known}, asks);
    ok &= check({15, 15, false}, asks);
    for (const Case& c : {Case{15, 15}, Case{15, 60}, Case{240, 240}, Case{15, 15, false}})
        ok &= check({c.width, c.chart, c.told_hours, 0, Off::none, -1, true}, asks);
    for (const Off off : {Off::by_dates, Off::by_list}) {
        for (const int chart : {15, 60, 240}) ok &= check({15, chart, true, 0, off}, asks);
        ok &= check({15, 15, true, 904, off}, asks);
    }
    for (const Extra extra : {Extra::by_hours, Extra::by_list}) {
        for (const int chart : {15, 60, 240})
            ok &= check({15, chart, true, 0, Off::none, -1, false, Around::chart, extra}, asks);
        ok &= check({15, 15, true, 904, Off::none, -1, false, Around::chart, extra}, asks);
    }
    std::vector<Ask> nested;
    std::copy_if(asks.begin(), asks.end(), std::back_inserter(nested),
                 [](const Ask& ask) { return ask.way == Way::inside; });
    for (const Around around : {Around::written, Around::made})
        for (const int minutes : {15, 60, 240})
            ok &= check({15, minutes, true, 0, Off::none, -1, false, around}, nested);
    // A day of the exchange's own bars is stamped at the opening of the regular hours or of the early
    // ones. The rows begin with an early one, and by then the day before them is over.
    const std::vector<Ask> day{{"D", Way::written, false, false}, {"D", Way::written, true, false}};
    for (const int stamped : {first_early, regular_open})
        for (const Case& c : {Case{15, 15}, Case{15, 60}, Case{60, 60}})
            ok &= check({c.width, c.chart, true, 0, Off::none, stamped}, day);
    return ok ? 0 : 1;
}
