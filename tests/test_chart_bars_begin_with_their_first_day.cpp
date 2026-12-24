#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string>
#include <utility>
#include <vector>

// Bars of two or three days are handed in for the chart, and the orders fill on the exchange's days, or on two bars of
// an hour a day. "On a chart of several days each one opens a chart bar, with the day that its time names: where the
// market opens that day earlier, as on the evening before midnight, the chart bar opens then, and time says so"
// (strategy_set_chart_bars in pineforge.h). So the bars can be stamped at the market's opening, at midnight of their
// first date on the exchange's clock, or at midnight in UTC, and the days can have each of these stamps, too.
// The script places its orders as a chart bar closes. The day behind it falls to its low first and rises then, both in
// its first hour. A stop and a limit for it fill there, each at its own price. If a run took that day for the last one
// of the bar before, it would fill the stop at a later and worse price, and the limit never. And a stop for the first
// day behind the next chart bar, which the script takes back as that bar closes, would fill at a price that the chart
// hasn't had yet. The magnifier walks the days, and without it the chart bar has its own four prices.
// Corn's hours put the night of a Monday on Friday's evening, and the market trades it on Sunday's. The last market
// here trades it on Friday's evening itself. A list of all trading days tells which it is, and so do days stamped at
// their openings and bars of an hour. Days at midnight on the exchange's clock don't, nor those at a time between the
// night and the day. So without a list a chart bar that begins with a Monday keeps the time with which it was handed in
// there. Sydney's shares are open already at midnight in UTC. The dates and the prices are made up.
// "`time_close` is the end of the bar's last trading" (docs/pages/mtf.md), so the bar in front of such a Monday closes
// on Friday, although the hours open the Monday before the next bar begins.
// A request for a day shows the bar's first day with lookahead, and without it the last one that is over by the bar's
// close. Midnight in UTC lies in a pause ahead of corn's night on Sunday, and the first day is Monday there, too.
// In the last scenes a Thursday is off, and nobody tells the run. In the last market the night of the Friday trades on
// Wednesday's evening then, and by the hours it is the Thursday's. A chart bar that begins with the Friday begins with
// that night. Days stamped at midnight don't show it. They don't show either where the bar in front closes.
// A file can also count every weekday. So the Thursday can be the last one of the bar in front, or the first one of a
// bar that carries its date. In corn's market the night of the Friday trades on Thursday's evening. The last day ahead
// of the Thursday is the Wednesday there, which opened with a night as well, and it stays in the bar in front.
// The data end inside the last chart bar or with it. It holds as many days as the others all the same. Bars of four
// days with a Thursday off end two days behind the data here, also where they are stamped ahead of the opening.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
// Monday, 7 January 2030, the fifth weekday of the year. Bars of several days are counted from the first one on.
constexpr Stamp monday = native_calendar::native_civil_days(2030, 1, 7);
constexpr int days = 25, days_asked = 20;

struct Market {
    const char *hours, *zone, *type;
    // The opening, midnight, the second hour and the close, in minutes from the date's start in UTC.
    int opens, midnight, later, closes;
    // Whether the hours have the night of a Monday on Friday's evening, and whether it trades there.
    bool split = false, on_friday = false;
};
constexpr Market markets[]{{"0930-1600", "America/New_York", "stock", 870, 300, 1020, 1260},
                           {"1000-1600", "Australia/Sydney", "stock", -60, -660, 90, 300},
                           {"1800-1700", "America/New_York", "futures", -60, 300, 1020, 1320},
                           {"1700-1700", "America/New_York", "forex", -120, 300, 1020, 1320},
                           {"1900-0745,0830-1320:23456", "America/Chicago", "futures", 60, 360, 1080, 1160, true},
                           {"1500-0500,0845-1345:23456", "Asia/Taipei", "futures", -1020, -480, 45, 345, true, true}};

enum Stamped { opening, midnight, utc, hours };
constexpr const char* stamps[]{"their opening", "midnight", "midnight in UTC", "bars of an hour"};

// The Thursdays of the first and of the second week.
constexpr int thursdays[]{3, 8};

struct Calendar {
    const Market& market;
    int off = 0;                 // a weekday without trades. The days from this number on lie a weekday later then
    bool every_weekday = false;  // whether bars of several days count it

    static constexpr Stamp on(int weekday, int minutes) {
        return ((monday + weekday / 5 * 7 + weekday % 5) * 1440 + minutes) * minute;
    }
    constexpr int weekday(int day) const { return day + (off && day >= off ? 1 : 0); }
    constexpr bool on_monday(int day) const { return weekday(day) % 5 == 0; }
    constexpr Stamp at(int day, int minutes) const { return on(weekday(day), minutes); }
    // A night of the last market trades right behind the last day in front of it.
    constexpr Stamp opening_of(int day) const {
        const int dates = on_monday(day) ? 2 : off && day == off ? 1 : 0;
        return at(day, market.opens - (market.on_friday ? dates * 1440 : 0));
    }
    constexpr Stamp stamp_of(Stamped stamped, int day) const {
        return stamped == opening ? opening_of(day) : at(day, stamped == midnight ? market.midnight : 0);
    }
};
constexpr double price_of(int day) { return 10.0 * (day + 1); }

Bar bar_of(int first, int last, Stamp stamp) {
    return {price_of(first), price_of(last) + 6, price_of(first) - 1, price_of(last) + 5, 1, stamp};
}

struct Span {
    int first, last;  // its days
    int begins;       // the weekday with which its count begins
};
std::vector<Span> chart_of(const Calendar& calendar, int count) {
    std::vector<Span> chart;
    int held = -1;
    for (int day = 0; day < days; ++day) {
        const int place = (calendar.every_weekday ? calendar.weekday(day) : day) + 4;
        if (std::exchange(held, place / count) != place / count)
            chart.push_back({day, day, calendar.every_weekday ? std::max(held * count - 4, 0) : calendar.weekday(day)});
        chart.back().last = day;
    }
    return chart;
}

enum class Kind { stop, limit, taken_back };
constexpr const char* kinds[]{"stops", "limits", "stops that are taken back"};

struct Placed {
    double price;
    std::size_t bar;  // of the chart, in which it has to fill
};

class Script final : public source::PineStrategyHost {
public:
    std::vector<Bar> chart;  // with the times that the script reads
    std::vector<Stamp> closes;
    std::vector<std::pair<double, double>> days_read;  // the close of the requested day, with lookahead and without
    std::vector<Placed> placed;

    // Every second chart bar gets an order, from `first` on.
    Script(const Market& market, Kind kind, std::vector<Span> spans, std::size_t first)
        : kind_(kind), spans_(std::move(spans)), first_(first) {
        configure_pine_strategy(source::PineStrategyConfig{});
        set_syminfo_type(market.type);
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        set_syminfo_mintick(0.01);
    }

private:
    const Kind kind_;
    const std::vector<Span> spans_;
    const std::size_t first_;
    double ahead_ = 0, over_ = 0;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (const bool ahead : {false, true})
            register_security_eval(ahead, std::string("D"), input_tf_, ahead);
    }
    void evaluate_security(int ahead, const Bar& bar, bool) override { (ahead ? ahead_ : over_) = bar.close; }
    void on_source_bar(const Bar& bar) override {
        chart.push_back(bar);
        chart.back().timestamp = current_bar_.timestamp;
        closes.push_back(time_close());
        days_read.emplace_back(ahead_, over_);
        const std::size_t place = chart.size() - 1, next = place + (kind_ == Kind::taken_back ? 2 : 1);
        if (place % 2 != first_) {
            strategy_cancel("order");
            strategy_close("order");
            return;
        }
        if (next >= spans_.size() || spans_[next].first >= days_asked) return;
        constexpr double unset = std::numeric_limits<double>::quiet_NaN();
        const double price = price_of(spans_[next].first) + (kind_ == Kind::limit ? -0.5 : 3);
        if (kind_ != Kind::taken_back) placed.push_back({price, next});
        if (kind_ == Kind::limit) strategy_entry("order", true, price, unset, 1);
        else strategy_entry("order", true, unset, price, 1);
    }
};

std::vector<Bar> rows_of(const Calendar& calendar, Stamped stamped) {
    std::vector<Bar> rows;
    for (int day = 0; day < days; ++day) {
        if (stamped != hours) {
            rows.push_back(bar_of(day, day, calendar.stamp_of(stamped, day)));
            continue;
        }
        const double price = price_of(day);
        rows.push_back({price, price + 4, price - 1, price + 3.5, 1, calendar.opening_of(day)});
        rows.push_back({price + 3.5, price + 6, price + 3.4, price + 5, 1, calendar.at(day, calendar.market.later)});
    }
    return rows;
}

bool check(const Calendar& calendar, int count, Stamped stamped, Stamped chart_stamped, bool listed, bool magnifier) {
    const Market& market = calendar.market;
    const auto rows = rows_of(calendar, stamped);
    const auto spans = chart_of(calendar, count);
    const auto timeframe = std::to_string(count) + "D";
    const std::string name = std::string("[") + market.hours + ", chart " + timeframe + " stamped at "
        + stamps[chart_stamped] + (stamped == hours ? ", on " : ", on days stamped at ") + stamps[stamped]
        + (listed ? ", listed" : "") + (calendar.off ? ", weekday " + std::to_string(calendar.off) + " off" : "")
        + (calendar.every_weekday ? " and counted" : "") + (magnifier ? ", magnified] " : "] ");
    std::vector<Bar> own;
    for (const Span& span : spans)
        own.push_back(bar_of(span.first, span.last, chart_stamped == opening
            ? calendar.opening_of(span.first)
            : Calendar::on(span.begins, chart_stamped == midnight ? market.midnight : 0)));
    std::vector<std::pair<Stamp, Stamp>> list;
    for (int day = 0; listed && day < days; ++day)
        list.emplace_back(calendar.opening_of(day), calendar.at(day, market.closes));
    // Midnight ahead of the opening stays, and so does the time of a bar where nothing shows a Monday's night. A
    // Friday's is on Thursday's evening then.
    const bool shown = listed || !market.split || stamped == opening || stamped == hours
        || (stamped == utc && !market.on_friday);
    const auto time_of = [&](std::size_t bar) {
        const int day = spans[bar].first;
        if (!shown && calendar.on_monday(day)) return own[bar].timestamp;
        return std::min(own[bar].timestamp, shown ? calendar.opening_of(day) : calendar.at(day, market.opens));
    };
    bool right = true;
    for (const Kind kind : {Kind::stop, Kind::limit, Kind::taken_back}) {
        // Every second chart bar gets an order, and with the magnifier the other ones do.
        const std::size_t first = (static_cast<std::size_t>(kind) + (magnifier ? 1 : 0)) % 2;
        Script script(market, kind, spans, first);
        const bool taken = script.set_chart_bars(own.data(), static_cast<int>(own.size()))
            && (!listed || script.set_symbol_calendar(list));
        if (taken) script.run(rows.data(), static_cast<int>(rows.size()), stamped == hours ? "60" : "1D",
                              timeframe, magnifier);
        if (!taken || !script.last_error().empty() || script.chart.size() != spans.size()) {
            std::cerr << "FAIL " << name << "expected " << spans.size() << " chart bars without an error, got "
                      << script.chart.size() << ", '" << script.last_error() << "'\n";
            return false;
        }
        for (std::size_t bar = 0; right && bar < spans.size(); ++bar) {
            const Bar &got = script.chart[bar], &want = own[bar];
            // The data can end inside the last one, which "holds as many days as the timeframe says"
            // (strategy_set_chart_bars), also in a file that counts the Thursday.
            const bool last = bar + 1 == spans.size();
            const int counted = calendar.every_weekday ? spans[bar].begins + count - 1
                                                       : calendar.weekday(spans[bar].first + count - 1);
            // The list, `session_holidays` or `session_corrections` can say with which day a chart bar ends. "Told by
            // none of them, the bar lasts to its usual end" (docs/pages/mtf.md), and nobody tells of the Thursday. So
            // nothing is asked of a close that hangs on it: that of a bar which counts it as its last day, and of one
            // that ends with the Friday whose night the hours give to the Thursday.
            const bool untold = calendar.off
                && ((spans[bar].last + 1 == calendar.off && (!shown || counted == calendar.off))
                    || (spans[bar].last == calendar.off && market.on_friday && stamped == opening));
            const Stamp closes = untold ? script.closes[bar]
                : Calendar::on(last ? counted : calendar.weekday(spans[bar].last), market.closes);
            // The rows of an hour end inside the last day. Nothing says whether it is over all the same where the chart
            // bar has all of its days.
            const auto& read = script.days_read[bar];
            const bool cut = last && stamped == hours, whole = cut && calendar.every_weekday;
            const std::pair<double, double> wanted{price_of(spans[bar].first) + 5,
                                                   whole ? read.second : price_of(spans[bar].last - cut) + 5};
            if (got.open == want.open && got.close == want.close && got.timestamp == time_of(bar)
                && script.closes[bar] == closes && read == wanted) continue;
            right = false;
            std::cerr << "FAIL " << name << "chart bar " << bar + 1 << ": expected " << want.open << " to "
                      << want.close << " from " << time_of(bar) << " to " << closes << ", days " << wanted.first
                      << " and " << wanted.second << ", got " << got.open << " to " << got.close << " from "
                      << got.timestamp << " to " << script.closes[bar] << ", days " << read.first << " and "
                      << read.second << '\n';
        }
        ReportC report{};
        script.fill_report(&report);
        bool same = report.trades_len == static_cast<int>(script.placed.size());
        std::string filled;
        for (int i = 0; i < report.trades_len; ++i) {
            const auto& trade = report.trades[i];
            filled += " " + std::to_string(trade.entry_price);
            if (!same) continue;
            const Placed& order = script.placed[static_cast<std::size_t>(i)];
            same = std::fabs(trade.entry_price - order.price) < 1e-9
                && trade.entry_time >= time_of(order.bar)
                && (order.bar + 1 == spans.size() || trade.entry_time < time_of(order.bar + 1));
        }
        BacktestEngine::free_report(&report);
        if (same) continue;
        right = false;
        std::cerr << "FAIL " << name << kinds[static_cast<int>(kind)] << ": expected fills at";
        for (const Placed& order : script.placed) std::cerr << ' ' << order.price;
        std::cerr << " in the chart bars behind the orders, got" << filled << '\n';
    }
    return right;
}
}  // namespace

int main() {
    bool right = true;
    const auto play = [&](const Calendar& calendar, bool listed) {
        for (const int count : {2, 3})
            for (const Stamped stamped : {opening, midnight, utc, hours})
                for (const Stamped chart_stamped : {opening, midnight, utc})
                    for (const bool magnifier : {false, true})
                        if (!calendar.every_weekday || chart_stamped != opening)  // a day off has none
                            right = check(calendar, count, stamped, chart_stamped, listed, magnifier) && right;
    };
    for (const Market& market : markets)
        for (const bool listed : {false, true}) play({market}, listed);
    const Market &corn = markets[std::size(markets) - 2], &on_fridays = markets[std::size(markets) - 1];
    play({on_fridays, thursdays[1]}, false);
    for (const Market* const market : {&corn, &on_fridays})
        for (const int off : thursdays) play({*market, off, true}, false);
    for (const Stamped chart_stamped : {midnight, utc})
        right = check({markets[0], thursdays[0], true}, 4, opening, chart_stamped, false, false) && right;
    return right ? 0 : 1;
}
