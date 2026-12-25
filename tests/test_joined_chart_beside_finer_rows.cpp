#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// The run joins its chart from shorter bars, and the requests read bars of an hour beside them, and of half an hour in
// a second feed. Each chart bar takes the hours of its own dates. So a request without lookahead shows the last one of
// them, and nothing from behind it.
// With lookahead it shows the first one, also where the dates ahead of it don't trade. The chart's bars can be handed
// in, too: as the run joins them, or as a list that counts only the dates that traded, or every weekday. Nobody tells
// the run of the dates without trades. Forex counts them for two or three days all the same, and is out of step with
// the one list, as other markets are with the other. Or the run knows all of its trading days, told at once or one by
// one, and counts these alone. The data end inside a chart bar, and that one isn't shown. The prices are made up: each
// hour trades at its own number.
// A bar of several days that was handed in begins "with the day that its time names" (strategy_set_chart_bars in
// pineforge.h), also where it is stamped at midnight and that day opens on the evening before. Beside a daily file "a
// week or a month that you hand in can have any stamp inside the first day that the file has for it"
// (docs/pages/mtf.md): midnight of its date, or the time at which the market opens it.
// Where the hours have a night in front of the day, the one ahead of a day off trades, too. It counts for the next day
// that does, so it is in the next chart bar where a bar ends with the last day before the day off. That can be the
// first one of the chart. The hours put the night of a Monday on Friday's evening, and the market can trade it on
// Sunday's. A daily file can stamp its days at their close, also where the next one opens at once. Where it stamps the
// first day of a chart bar inside the hours of the day before, the run can't say which hours a bar has, and is refused.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

struct Market {
    const char *hours, *type;
    int opens, closes;   // in minutes from the midnight of a day's own date
    bool every_weekday;  // counts for several days, also without trades
    int night;           // its hours, from 17:00 on. The daily bars of such a file tell only their dates
    bool on_sundays = false;  // whether the night of a Monday trades on Sunday's evening, not on Friday's
};
constexpr Market markets[]{{"0930-1600", "stock", 570, 960, false, 0},
                           {"1800-1700:23456", "futures", -360, 1020, false, 0},
                           {"1700-1700:23456", "forex", -420, 1020, true, 0}};
constexpr Market with_nights{"1700-0100,0900-1500:23456", "futures", 540, 900, false, 8};
constexpr Market with_sundays{"1700-0100,0900-1500:23456", "futures", 540, 900, false, 8, true};
constexpr Market round_the_clock{"1700-1700", "forex", -420, 1020, true, 0};

// The weekdays from Monday, 1 January 2029 on, to a Thursday in May. Nothing trades on four of them, one a Monday.
constexpr int weekdays = 89;
constexpr bool off(int weekday) { return weekday == 21 || weekday == 37 || weekday == 52 || weekday == 65; }
// Two Fridays, one of them the last one of March, a Wednesday and a Monday.
constexpr bool off_behind_a_night(int weekday) {
    return weekday == 24 || weekday == 37 || weekday == 45 || weekday == 64;
}
// Four Mondays, one of them the first weekday of April and one the last, a Wednesday and a Tuesday.
constexpr bool off_behind_a_sunday(int weekday) {
    return weekday == 30 || weekday == 37 || weekday == 41 || weekday == 45 || weekday == 65 || weekday == 85;
}
// Two Tuesdays. The last bar of two days and that of three have the second one.
constexpr bool off_in_the_last_bar(int weekday) { return weekday == 41 || weekday == 86; }
constexpr bool always_open(int) { return false; }
constexpr Stamp date_of(int weekday) {
    return native_calendar::native_civil_days(2029, 1, 1) + weekday / 5 * 7 + weekday % 5;
}
constexpr Stamp at(int weekday, int minutes) { return (date_of(weekday) * 1440 + minutes) * 60'000; }
constexpr Stamp opening_of(const Market& market, int weekday) {
    const int dates_before = weekday % 5 || market.on_sundays ? 1 : 3;
    return at(weekday, market.night ? 17 * 60 - dates_before * 1440 : market.opens);
}

struct Day {
    int weekday, first, last;  // its hours
};
struct Data {
    int from;  // the weekday with which they begin
    std::vector<Day> days;
    std::vector<Bar> daily, hourly, halves;
};
// The night in front of a day off trades, too, and counts for the next day that does. None follows a day off.
Data data_of(const Market& market, bool (*closed)(int), int from = 0) {
    Data data{from, {}, {}, {}, {}};
    int hour = 0, first = 1;
    const auto trade = [&](Stamp stamp, bool whole) {
        const double price = ++hour;
        data.hourly.push_back({price, price, price, price, 1, stamp});
        data.halves.push_back({price, price, price, price, whole ? 0.5 : 1, stamp});
        if (whole) data.halves.push_back({price, price, price, price, 0.5, stamp + 1'800'000});
    };
    for (int weekday = from; weekday < weekdays; ++weekday) {
        for (int i = 0; i < market.night && !(weekday && closed(weekday - 1)); ++i)
            trade(opening_of(market, weekday) + i * Stamp{3'600'000}, true);
        if (closed(weekday)) continue;
        for (int minutes = market.opens; minutes < market.closes; minutes += 60)
            trade(at(weekday, minutes), minutes + 30 < market.closes);  // a day can end with half an hour
        const double open = first, close = hour;
        const Stamp stamp = at(weekday, market.night ? 0 : market.opens);
        data.daily.push_back({open, close, open, close, close - open + 1, stamp});
        data.days.push_back({weekday, first, hour});
        first = hour + 1;
    }
    return data;
}

// The chart's bars: the places of their first and their last date among those that traded.
struct Span {
    std::size_t first, last;
};
std::vector<Span> chart_of(const std::string& timeframe, const Data& data, bool every_weekday) {
    const auto& days = data.days;
    // Several days are counted from the first one of the year on.
    const auto period = [&](std::size_t at) {
        const int weekday = days[at].weekday;
        if (timeframe == "1W") return weekday / 5;
        if (timeframe == "1M") return native_calendar::native_civil_date(date_of(weekday)).month;
        return (every_weekday ? weekday : data.from + static_cast<int>(at)) / std::stoi(timeframe);
    };
    std::vector<Span> chart;
    for (std::size_t at = 0; at < days.size(); ++at) {
        if (chart.empty() || period(at) != period(at - 1)) chart.push_back({at, at});
        chart.back().last = at;
    }
    if (timeframe != "1D") chart.pop_back();     // the data end inside it
    if (data.from) chart.erase(chart.begin());  // and began inside this one
    return chart;
}

struct Request {
    const char* timeframe;
    bool ahead, array;
};
constexpr Request requests[]{{"60", false, false}, {"60", true, false}, {"60", false, true},
                             {"1D", false, false}, {"1D", true, false}, {"1W", false, false},
                             {"30", false, false}, {"30", true, false}};

// The hours that a requested bar or an array holds, and how much traded there, counted in half hours.
struct Shown {
    int first = 0, last = 0, count = 0;
    void add(const Bar& bar) {
        if (!count) first = static_cast<int>(bar.open);
        last = static_cast<int>(bar.close);
        count += static_cast<int>(2 * bar.volume);
    }
    bool operator==(const Shown& other) const {
        return first == other.first && last == other.last && count == other.count;
    }
    std::string text() const {
        if (!count) return "nothing";
        return std::to_string(first) + '-' + std::to_string(last) + " (" + std::to_string(count) + ')';
    }
};

Shown expected(const Request& request, const Market& market, const std::vector<Day>& days, const Span& bar) {
    const auto hours = [](int first, int last) { return Shown{first, last, 2 * (last - first + 1)}; };
    const Day &opening = days[bar.first], &closing = days[bar.last];
    const std::string timeframe = request.timeframe;
    if (request.array) return hours(opening.first, closing.last);
    const int hour = request.ahead ? opening.first : closing.last;
    if (timeframe == "60") return hours(hour, hour);
    // All of a share's last hour trades in its first half.
    if (timeframe == "30")
        return Shown{hour, hour, !request.ahead && (market.closes - market.opens) % 60 ? 2 : 1};
    if (timeframe == "1D") {
        const Day& day = request.ahead ? opening : closing;
        return hours(day.first, day.last);
    }
    // The last week that is over with the chart bar's last date.
    const int week = (closing.weekday + 1) / 5 - 1;
    int first = 0, last = -1;
    for (const Day& day : days) {
        if (day.weekday / 5 != week) continue;
        if (!first) first = day.first;
        last = day.last;
    }
    return first ? hours(first, last) : Shown{};
}

// Each request stands in the script's text once, and is made once more while the script runs.
struct Script final : source::PineStrategyHost {
    std::vector<std::vector<Shown>> reads;  // by the chart bar

    explicit Script(const Market& market) : current_(std::size(requests)), selected_(current_) {
        set_syminfo_type(market.type);
        set_syminfo_timezone("UTC");
        set_syminfo_session(market.hours);
        runtime_contexts().enable_history();
    }

private:
    struct Made final : RuntimeContextEvaluator {
        Script& script;
        source::PineRuntimeSecurityCursor cursor;
        Shown shown{};

        Made(Script& host, source::PineRuntimeSecurityCursor made) : script(host), cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool) {
                const source::PineRuntimeSecurityScope body(script, cursor);
                if (!cursor.lower_array) shown = {};
                shown.add(bar);
            }, [&] {
                if (cursor.lower_array) shown = {};
            });
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };
    // A generated script keeps a second value of a request, and asks which one to read.
    std::vector<Shown> current_, selected_;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        int id = 0;
        for (const Request& request : requests) {
            if (request.array) register_security_lower_tf_eval(id++, request.timeframe, input_tf_);
            else register_security_eval(id++, request.timeframe, input_tf_, request.ahead);
        }
    }
    void evaluate_security(int id, const Bar& bar, bool) override {
        const auto place = static_cast<std::size_t>(id);
        if (!requests[place].array || security_lower_tf_sub_bar_index(id) == 0) current_[place] = {};
        current_[place].add(bar);
        if (current_request_delivery(id).eligible) selected_[place] = current_[place];
    }
    void clear_security(int id) override { current_[static_cast<std::size_t>(id)] = {}; }
    void on_source_bar(const Bar&) override {
        auto shown = current_;
        for (std::size_t i = 0; i < shown.size(); ++i)
            if (current_request_read(static_cast<int>(i)).action == source::PineRequestReadAction::Selected)
                shown[i] = selected_[i];
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < std::size(requests); ++i) {
            const Request& request = requests[i];
            const auto handle = service.get_or_create({i + 1, request.timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(
                    *this, make_runtime_security_cursor(request.timeframe, request.ahead, false, request.array));
            });
            service.advance(handle, runtime_security_frontier());
            shown.push_back(dynamic_cast<Made&>(service.published(handle)).shown);
        }
        reads.push_back(std::move(shown));
    }
};

enum class Way { joined, handed_in, copied, by_weekdays, by_trades, dated };
const char* const ways[]{"joined by the run", "handed in as the run joins it", "handed in by the dates that traded",
                         "handed in by every weekday", "handed in with the first trades for stamps",
                         "handed in with the dates for stamps"};

std::vector<Span> chart_of(const std::string& timeframe, const Data& data, const Market& market, Way way, bool told) {
    return chart_of(timeframe, data, way == Way::by_weekdays || (market.every_weekday && way != Way::copied && !told));
}
std::vector<Bar> bars_of(const Market& market, const Data& data, const std::vector<Span>& chart, Way way) {
    std::vector<Bar> bars;
    for (const Span& span : chart) {
        const Day &opening = data.days[span.first], &closing = data.days[span.last];
        const double open = opening.first, close = closing.last;
        const Stamp stamp = way == Way::dated ? at(opening.weekday, 0)
            : way == Way::by_trades ? data.hourly[static_cast<std::size_t>(opening.first - 1)].timestamp
                                    : opening_of(market, opening.weekday);
        bars.push_back({open, close, open, close, close - open + 1, stamp});
    }
    return bars;
}

enum class Days { untold, at_once, one_by_one };
const char* const told[]{"", ", its trading days told at once", ", its trading days told one by one"};

// All trading days, also some behind the data.
bool tell(Script& script, const Market& market, Days how) {
    if (how == Days::untold) return true;
    std::vector<SessionDates::value_type> days;
    for (int weekday = 0; weekday < weekdays + 30; ++weekday)
        if (!off(weekday)) days.emplace_back(at(weekday, market.opens), at(weekday, market.closes));
    if (how == Days::at_once) return script.set_symbol_calendar(days);
    script.set_syminfo_metadata("symbol_calendar_days", static_cast<double>(days.size()));
    for (std::size_t i = 0; i < days.size(); ++i) {
        const auto place = std::to_string(i);
        script.set_syminfo_metadata("symbol_calendar_open:" + place, static_cast<double>(days[i].first));
        script.set_syminfo_metadata("symbol_calendar_close:" + place, static_cast<double>(days[i].second));
    }
    return true;
}

bool check(const Market& market, const Data& data, const std::string& timeframe, Way way, Days how,
           bool hours_alone = false) {
    const auto count = [](const std::vector<Bar>& bars) { return static_cast<int>(bars.size()); };
    const auto chart = chart_of(timeframe, data, market, way, how != Days::untold);
    const auto own = bars_of(market, data, chart, way);
    const bool in_day = timeframe == "1D";
    const auto& input = in_day ? data.halves : data.daily;
    const std::string name = std::string("[") + market.hours + ", chart " + timeframe + ", "
        + ways[static_cast<int>(way)] + told[static_cast<int>(how)] + "] ";

    Script script(market);
    const bool taken = tell(script, market, how)
        && script.set_aux_security_feed(data.hourly.data(), count(data.hourly), "60")
        && (in_day || script.set_aux_security_finer_feed(data.halves.data(), count(data.halves), "30"))
        && (way == Way::joined || script.set_chart_bars(own.data(), count(own)));
    if (taken) script.run(input.data(), count(input), in_day ? "30" : "1D", timeframe);
    if (!taken || !script.last_error().empty() || script.reads.size() != own.size()) {
        std::cerr << "NOT COMPARED " << name << "expected " << own.size() << " chart bars without an error, got "
                  << script.reads.size() << ", '" << script.last_error() << "'\n";
        return false;
    }
    bool right = true;
    for (std::size_t i = 0; i < 2 * std::size(requests); ++i) {
        const Request& request = requests[i % std::size(requests)];
        const std::string asked = request.timeframe;
        // The second feed serves the requests that stand in the script's text, and a chart of days has none here.
        if (asked == "30" && (in_day || i >= std::size(requests))) continue;
        // Which requested day or week a night ahead of a day off is in, is another question, and so is when a week is
        // over that ends without a close.
        if (hours_alone && (asked == "1D" || asked == "1W")) continue;
        int wrong = 0;
        std::string first;
        for (std::size_t bar = 0; bar < own.size(); ++bar) {
            const Shown want = expected(request, market, data.days, chart[bar]), &got = script.reads[bar][i];
            if (got == want || wrong++) continue;
            first = "bar " + std::to_string(bar + 1) + " with the hours "
                + std::to_string(data.days[chart[bar].first].first) + '-'
                + std::to_string(data.days[chart[bar].last].last) + ": expected " + want.text() + ", got " + got.text();
        }
        if (!wrong) continue;
        right = false;
        std::cerr << "FAIL " << name << '"' << request.timeframe << '"' << (request.array ? " as an array" : "")
                  << (request.ahead ? " with lookahead" : "")
                  << (i < std::size(requests) ? "" : ", made during the run") << ": " << wrong << " of " << own.size()
                  << " chart bars, first " << first << '\n';
    }
    return right;
}

bool refused(const Market& market, const Data& data, const std::string& timeframe, Way way) {
    const auto own = bars_of(market, data, chart_of(timeframe, data, market, way, false), way);
    Script script(market);
    const bool taken = script.set_aux_security_feed(data.hourly.data(), static_cast<int>(data.hourly.size()), "60")
        && (way == Way::joined || script.set_chart_bars(own.data(), static_cast<int>(own.size())));
    if (taken) script.run(data.daily.data(), static_cast<int>(data.daily.size()), "1D", timeframe);
    if (taken && script.reads.empty()
        && script.last_error().find("requires at least one native chart bar") != std::string::npos) return true;
    std::cerr << "FAIL [" << market.hours << ", chart " << timeframe << ", " << ways[static_cast<int>(way)]
              << "] expected a refusal, got " << script.reads.size() << " chart bars, '" << script.last_error()
              << "'\n";
    return false;
}
}  // namespace

int main() {
    bool right = true;
    for (const Market& market : markets) {
        const Data data = data_of(market, off);
        const auto play = [&](const char* timeframe, Way way, Days how) {
            right = check(market, data, timeframe, way, how) && right;
        };
        for (const char* const timeframe : {"1D", "2D", "3D", "1W", "1M"})
            for (const Way way : {Way::joined, Way::handed_in})
                for (const Days how : {Days::untold, Days::at_once, Days::one_by_one}) play(timeframe, way, how);
        for (const char* const timeframe : {"2D", "3D", "1W", "1M"})
            for (const Days how : {Days::untold, Days::at_once, Days::one_by_one}) play(timeframe, Way::dated, how);
        const Data ends_off = data_of(market, off_in_the_last_bar);
        for (const char* const timeframe : {"2D", "3D"}) {
            play(timeframe, Way::copied, Days::untold);
            right = check(market, ends_off, timeframe, Way::by_weekdays, Days::untold) && right;
        }
    }
    const Data nights = data_of(with_nights, always_open), ahead = data_of(with_nights, off_behind_a_night);
    const Data sundays = data_of(with_sundays, always_open), behind = data_of(with_sundays, off_behind_a_sunday);
    Data at_closes = data_of(round_the_clock, off);
    for (std::size_t day = 0; day < at_closes.days.size(); ++day)
        at_closes.daily[day].timestamp = at(at_closes.days[day].weekday, round_the_clock.closes);
    // These begin with a Tuesday, the second day of a chart bar. The Wednesday is off, and so is a later Monday.
    const Data inside = data_of(with_nights, [](int weekday) { return weekday == 2 || weekday == 40; }, 1);
    for (const Way way : {Way::joined, Way::handed_in, Way::by_trades, Way::dated}) {
        for (const char* const timeframe : {"2D", "3D", "1W", "1M"}) {
            right = check(with_nights, nights, timeframe, way, Days::untold) && right;
            right = check(with_nights, ahead, timeframe, way, Days::untold, true) && right;
            right = check(with_sundays, sundays, timeframe, way, Days::untold) && right;
            right = check(with_sundays, behind, timeframe, way, Days::untold, true) && right;
        }
        for (const char* const timeframe : {"1W", "1M"})
            right = check(round_the_clock, at_closes, timeframe, way, Days::untold, true) && right;
        right = check(with_nights, inside, "2D", way, Days::untold, true) && right;
    }
    // A Wednesday that begins a bar of two or three days, and the first of March.
    constexpr struct {
        const char* timeframe;
        int weekday;
    } firsts[]{{"2D", 42}, {"3D", 42}, {"1M", 43}};
    for (const auto& first : firsts) {
        Data early = data_of(markets[2], off);
        for (std::size_t day = 0; day < early.days.size(); ++day)
            if (early.days[day].weekday == first.weekday) early.daily[day].timestamp = at(first.weekday - 1, 14 * 60);
        for (const Way way : {Way::joined, Way::handed_in})
            right = refused(markets[2], early, first.timeframe, way) && right;
    }
    return right ? 0 : 1;
}
