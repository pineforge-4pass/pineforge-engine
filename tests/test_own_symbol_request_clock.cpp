// Every time word and every session word in a request speaks of the requested
// bar, and a request of the chart's own symbol reads what the same request of
// another symbol with the same bars reads. What "D", "W" and "M" requests read
// was recorded on TradingView on 60-minute charts. With lookahead, with extended
// hours and in the chart's own timeframe the values follow from this rule.

#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

constexpr std::int64_t minute = 60'000;
constexpr std::int64_t day = 1440 * minute;

// The value of each word, by the word a script writes.
using Reading = std::map<std::string, std::int64_t>;

class Reader final : public source::PineStrategyHost {
public:
    std::string other;                 // the requested symbol, empty for the chart's own
    std::vector<std::string> targets;  // the requested timeframes
    bool array = false;                // request.security_lower_tf
    bool ahead = false;                // the requests look ahead
    bool beside_lookahead = false;     // one more request, whose values are not compared
    std::map<int, std::vector<Reading>> requested;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        int id = 0;
        for (const auto& tf : targets) {
            if (other.empty()) {
                if (array) register_security_lower_tf_eval(id, tf, input_tf_);
                else register_security_eval(id, tf, input_tf_, ahead);
            } else {
                if (array) register_security_lower_tf_eval(id, other, tf, input_tf_);
                else register_security_eval(id, other, tf, input_tf_, ahead);
            }
            ++id;
        }
        if (beside_lookahead) register_security_eval(id, "1D", input_tf_, true);
    }
    void evaluate_security(int id, const Bar& bar, bool) override {
        const auto at = static_cast<std::size_t>(id);
        if (at >= targets.size()) return;
        auto& bars = requested[id];
        // A request that looks ahead can read a bar more than once.
        if (ahead && !bars.empty() && bars.back().at("time") == bar.timestamp) return;
        bars.push_back(read(bar.timestamp, targets[at]));
    }
    void on_source_bar(const Bar&) override {}

private:
    bool change(std::int64_t open, const std::string& tf) const {
        // The first requested bar has none before it. Whichever instant takes
        // the place of the missing bar, nothing has changed yet.
        const auto before = pine_time_offset(open, 1, "", "", "", 0, false);
        return tf_change(is_na(before) ? 0 : before, open, tf, syminfo_.timezone, syminfo_.session);
    }
    Reading read(std::int64_t open, const std::string& target) const {
        const auto& tf = session_timeframe();
        const auto& zone = syminfo_.timezone;
        const auto& hours = syminfo_.session;
        return {
            {"time", open},
            {"time(\"D\")", pine_time(open, "1D", "", "", tf, zone, hours)},
            {"time(timeframe.period)", pine_time(open, tf, "", "", tf, zone, hours)},
            {"time_close", time_close()},
            {"time_close(\"W\")", pine_time_close(open, "1W", "", "", tf, zone, hours)},
            {"time_close(\"M\")", pine_time_close(open, "1M", "", "", tf, zone, hours)},
            {"timeframe.change(\"5\")", change(open, "5")},
            {"timeframe.change(\"60\")", change(open, "60")},
            {"timeframe.change(\"D\")", change(open, "1D")},
            {"timeframe.change(\"W\")", change(open, "1W")},
            {"timeframe.change(\"M\")", change(open, "1M")},
            {"timeframe.period", tf == target},
            {"timeframe.in_seconds()", tf_to_seconds(tf)},
            {"session.ismarket", session_ismarket_},
            {"session.ispremarket", pine_session_ispremarket(hours, zone, open)},
            {"session.ispostmarket", pine_session_ispostmarket(hours, zone, open)},
            {"session.isfirstbar", session_isfirstbar_},
            {"session.islastbar", session_islastbar_},
            {"session.isfirstbar_regular", session_isfirstbar_regular_},
            {"session.islastbar_regular", session_islastbar_regular_},
        };
    }
};

// One request and what each of its bars reads, in order.
struct Request {
    std::string tf;
    std::vector<Reading> bars;
    std::size_t spare = 0;  // bars at the end that are supplied but not compared
};

enum class From {
    chart, chart_beside_lookahead, chart_ahead, extended_chart, own_feed, other_symbol, other_ahead
};

const char* label(From from) {
    switch (from) {
        case From::chart: return "own symbol";
        case From::chart_beside_lookahead: return "own symbol beside a request with lookahead";
        case From::chart_ahead: return "own symbol with lookahead";
        case From::extended_chart: return "own symbol on a chart with extended hours";
        case From::own_feed: return "own symbol with bars of the requested timeframe";
        case From::other_symbol: return "other symbol";
        case From::other_ahead: return "other symbol with lookahead";
    }
    return "";
}

// Only the opening of a bar matters here, not its price.
Bar print_at(std::int64_t open) { return {10, 10, 10, 10, 1, open}; }

bool check(const std::string& row, const char* hours, const std::string& chart_tf,
           const std::vector<Bar>& chart, const std::vector<Request>& requests, From from) {
    const std::string name = std::string(hours) + " " + row + ", " + label(from);
    Reader host;
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session(hours);
    bool ready = host.set_syminfo_string("tickerid", "TEST:A");
    const bool other = from == From::other_symbol || from == From::other_ahead;
    if (other) {
        host.other = "TEST:B";
        ready = ready && host.set_symbol_facts(host.other, "timezone", "UTC")
            && host.set_symbol_facts(host.other, "session", "regular")
            && host.set_symbol_facts(host.other, "trading_hours", hours);
    }
    if (from == From::extended_chart) ready = ready && host.set_syminfo_string("session_kind", "extended");
    host.ahead = from == From::chart_ahead || from == From::other_ahead;
    host.beside_lookahead = from == From::chart_beside_lookahead;
    for (const auto& request : requests) {
        host.targets.push_back(request.tf);
        host.array = from != From::own_feed && tf_to_seconds(request.tf) < tf_to_seconds(chart_tf);
        std::vector<Bar> bars;
        std::vector<std::int64_t> ends;
        for (const auto& bar : request.bars) {
            bars.push_back(print_at(bar.at("time")));
            ends.push_back(bar.at("time_close"));
        }
        const int n = static_cast<int>(bars.size());
        // Finer bars of the chart's own symbol come in beside the chart's.
        if (host.array && !other)
            ready = ready && host.set_aux_security_feed(bars.data(), n, request.tf);
        if (from == From::own_feed)
            ready = ready && host.set_native_security_feed(request.tf, bars.data(), n);
        if (other)
            ready = ready && host.set_symbol_feed(host.other, request.tf, bars.data(), ends.data(), n);
    }
    if (ready) host.run(chart.data(), static_cast<int>(chart.size()), chart_tf, chart_tf);
    if (!ready || !host.last_error().empty() || host.last_run_status() != 0) {
        std::fprintf(stderr, "%s NOT COMPARED: setup %d status %d error '%s', want 1, 0 and none\n",
                     name.c_str(), ready, host.last_run_status(), host.last_error().c_str());
        return false;
    }
    bool ok = true;
    for (std::size_t id = 0; id < requests.size(); ++id) {
        const auto& request = requests[id];
        const auto& got = host.requested[static_cast<int>(id)];
        const auto count = request.bars.size() - request.spare;
        if (got.size() < count) {
            std::fprintf(stderr, "%s %s NOT COMPARED: got %zu bars, want %zu\n",
                         name.c_str(), request.tf.c_str(), got.size(), count);
            ok = false;
            continue;
        }
        std::set<std::string> failed;  // a word is reported once, on its first wrong bar
        for (std::size_t i = 0; i < count; ++i) {
            for (const auto& [word, want] : request.bars[i]) {
                const auto value = got[i].at(word);
                if (value == want || !failed.insert(word).second) continue;
                std::fprintf(stderr, "%s %s FAIL: bar %zu %s got %lld, want %lld\n", name.c_str(),
                             request.tf.c_str(), i, word.c_str(), static_cast<long long>(value),
                             static_cast<long long>(want));
            }
        }
        ok &= failed.empty();
    }
    return ok;
}

// The hours of a trading date, in minutes from its midnight.
struct Hours {
    const char* text;
    int open, close;
};
constexpr Hours by_day{"0930-1600", 570, 960};
constexpr Hours overnight{"1700-1600", -420, 960};  // opens the evening before

// Midnight of a date in 2025.
std::int64_t date(int month, int of_month) {
    return native_calendar::native_civil_days(2025, month, of_month) * day;
}

// Weeks count from a Monday: 1 January 1970 was a Thursday.
std::int64_t week_of(std::int64_t at) { return (at / day + 3) / 7; }
int month_of(std::int64_t at) { return native_calendar::native_civil_date(at / day).month; }

// Monday to Friday, both ends included.
std::vector<std::int64_t> weekdays(std::int64_t from, std::int64_t to) {
    std::vector<std::int64_t> dates;
    for (auto at = from; at <= to; at += day)
        if ((at / day + 3) % 7 < 5) dates.push_back(at);
    return dates;
}

std::vector<Bar> hourly_chart(const Hours& hours, const std::vector<std::int64_t>& dates) {
    std::vector<Bar> bars;
    for (const auto trading_date : dates)
        for (int at = hours.open; at < hours.close; at += 60)
            bars.push_back(print_at(trading_date + at * minute));
    return bars;
}

// What every bar of whole trading days reads: it begins at the opening of its
// first session, ends at the end of its last one, and is its own first and
// last bar. A shorter period changes on every bar but the first.
Reading whole_days(const Hours& hours, std::int64_t first, std::int64_t last, int seconds,
                   bool starts_run) {
    const auto open = first + hours.open * minute;
    return {
        {"time", open},
        {"time(\"D\")", open},
        {"time(timeframe.period)", open},
        {"time_close", last + hours.close * minute},
        {"timeframe.change(\"60\")", !starts_run},
        {"timeframe.change(\"D\")", !starts_run},
        {"timeframe.period", 1},
        {"timeframe.in_seconds()", seconds},
        {"session.ismarket", 1},
        {"session.ispremarket", 0},
        {"session.ispostmarket", 0},
        {"session.isfirstbar", 1},
        {"session.islastbar", 1},
        {"session.isfirstbar_regular", 1},
        {"session.islastbar_regular", 1},
    };
}

// The week and the month change on their first trading day.
Request days(const Hours& hours, const std::vector<std::int64_t>& dates) {
    Request request;
    request.tf = "1D";
    for (std::size_t i = 0; i < dates.size(); ++i) {
        auto bar = whole_days(hours, dates[i], dates[i], 86'400, i == 0);
        bar["timeframe.change(\"W\")"] = i > 0 && week_of(dates[i]) != week_of(dates[i - 1]);
        bar["timeframe.change(\"M\")"] = i > 0 && month_of(dates[i]) != month_of(dates[i - 1]);
        request.bars.push_back(bar);
    }
    return request;
}

// A week by its first and last trading date, the last trading date of the
// month it opens in, and whether it is the first one to open in that month.
// For a month, the last two speak of the week it opens in.
struct Span {
    std::int64_t first, last, other_last;
    bool other_changes;
};

Request spans(const std::string& unit, const std::string& other, int seconds, const Hours& hours,
              const std::vector<Span>& list) {
    Request request;
    request.tf = "1" + unit;
    for (const auto& span : list) {
        const bool starts_run = request.bars.empty();
        auto bar = whole_days(hours, span.first, span.last, seconds, starts_run);
        bar["timeframe.change(\"" + unit + "\")"] = !starts_run;
        bar["timeframe.change(\"" + other + "\")"] = span.other_changes;
        bar["time_close(\"" + other + "\")"] = span.other_last + hours.close * minute;
        request.bars.push_back(bar);
    }
    return request;
}

// "60" requested by a 60-minute chart: the chart's own bars. The last one of a
// day ends with the hours.
Request hourly(const Hours& hours, const std::vector<std::int64_t>& dates) {
    Request request;
    request.tf = "60";
    for (const auto trading_date : dates) {
        for (int at = hours.open; at < hours.close; at += 60) {
            const auto open = trading_date + at * minute;
            const bool starts_run = request.bars.empty();
            const bool opens_day = at == hours.open;
            const bool closes_day = at + 60 >= hours.close;
            request.bars.push_back({
                {"time", open},
                {"time(\"D\")", trading_date + hours.open * minute},
                {"time(timeframe.period)", open},
                {"time_close", trading_date + std::min(at + 60, hours.close) * minute},
                {"timeframe.change(\"60\")", !starts_run},
                {"timeframe.change(\"D\")", opens_day && !starts_run},
                {"timeframe.period", 1},
                {"timeframe.in_seconds()", 3600},
                {"session.ismarket", 1},
                {"session.ispremarket", 0},
                {"session.ispostmarket", 0},
                {"session.isfirstbar", opens_day},
                {"session.islastbar", closes_day},
                {"session.isfirstbar_regular", opens_day},
                {"session.islastbar_regular", closes_day},
            });
        }
    }
    return request;
}

// "5" requested by a 15-minute chart that trades around the clock. The last
// chart bar's three are not compared: what follows them is not supplied.
Request five_minutes(std::int64_t first, std::size_t count) {
    Request request;
    request.tf = "5";
    request.spare = 3;
    for (std::size_t i = 0; i < count; ++i) {
        const auto open = first + static_cast<std::int64_t>(i) * 5 * minute;
        const auto end = open + 5 * minute;
        const bool opens_day = open % day == 0;
        const bool closes_day = end % day == 0;
        request.bars.push_back({
            {"time", open},
            {"time(\"D\")", open - open % day},
            {"time(timeframe.period)", open},
            {"time_close", end},
            {"timeframe.change(\"5\")", i > 0},
            {"timeframe.change(\"60\")", i > 0 && opens_day},
            {"timeframe.change(\"D\")", i > 0 && opens_day},
            {"timeframe.change(\"W\")", 0},
            {"timeframe.change(\"M\")", 0},
            {"timeframe.period", 1},
            {"timeframe.in_seconds()", 300},
            {"session.ismarket", 1},
            {"session.ispremarket", 0},
            {"session.ispostmarket", 0},
            {"session.isfirstbar", i == 0 || opens_day},
            {"session.islastbar", closes_day},
            {"session.isfirstbar_regular", i == 0 || opens_day},
            {"session.islastbar_regular", closes_day},
        });
    }
    return request;
}
}  // namespace

int main() {
    // The week of 29 September holds 1 October but opens before it, so the
    // month changes on the week after.
    const std::vector<Span> weeks{
        {date(9, 1), date(9, 5), date(9, 30), false},
        {date(9, 8), date(9, 12), date(9, 30), false},
        {date(9, 15), date(9, 19), date(9, 30), false},
        {date(9, 22), date(9, 26), date(9, 30), false},
        {date(9, 29), date(10, 3), date(9, 30), false},
        {date(10, 6), date(10, 10), date(10, 31), true},
        {date(10, 13), date(10, 17), date(10, 31), false},
        {date(10, 20), date(10, 24), date(10, 31), false},
        {date(10, 27), date(10, 31), date(10, 31), false},
    };
    const std::vector<Span> months{
        {date(9, 1), date(9, 30), date(9, 5), false},
        {date(10, 1), date(10, 31), date(10, 3), true},
    };
    bool ok = true;
    for (const Hours& hours : {by_day, overnight}) {
        const std::vector<Request> table{
            days(hours, weekdays(date(9, 1), date(10, 31))),
            spans("W", "M", 604'800, hours, weeks),
            spans("M", "W", 2'628'003, hours, months),
        };
        const auto chart = hourly_chart(hours, weekdays(date(9, 1), date(11, 4)));
        for (const auto from : {From::chart, From::chart_beside_lookahead, From::chart_ahead,
                                From::extended_chart, From::other_symbol, From::other_ahead})
            ok &= check("D, W and M", hours.text, "60", chart, table, from);

        // The request reads a bar before the chart does, and its flags are that bar's.
        const auto few = weekdays(date(9, 25), date(10, 3));
        for (const auto from : {From::chart, From::chart_ahead, From::other_symbol})
            ok &= check("60 on a 60-minute chart", hours.text, "60", hourly_chart(hours, few),
                        {hourly(hours, few)}, from);

        // Monday 1 September closed: the week and the month open on Tuesday.
        auto dates = weekdays(date(8, 25), date(9, 12));
        dates.erase(std::find(dates.begin(), dates.end(), date(9, 1)));
        std::vector<Request> holiday{
            days(hours, dates),
            spans("W", "M", 604'800, hours, {
                {date(8, 25), date(8, 29), date(8, 29), false},
                {date(9, 2), date(9, 5), date(9, 30), true},
                {date(9, 8), date(9, 12), date(9, 30), false},
            }),
        };
        // Without a list of trading dates time("W") names that week by its Monday.
        holiday[1].bars[1].erase("time(timeframe.period)");
        dates.push_back(date(9, 15));
        const auto holiday_chart = hourly_chart(hours, dates);
        for (const auto from : {From::chart, From::chart_ahead, From::extended_chart, From::other_symbol})
            ok &= check("D and W with a closed Monday", hours.text, "60", holiday_chart, holiday, from);
    }
    // The chart's bars open at 23:35, 23:50 and 00:05, so midnight lies inside
    // one of them: a later bar of the run first, then its first bar.
    for (const bool first_bar : {false, true}) {
        const auto start = date(9, 10) - (first_bar ? 10 : 40) * minute;
        const std::size_t chart_bars = first_bar ? 3 : 5;
        const auto request = five_minutes(start, 3 * chart_bars);
        std::vector<Bar> chart;
        for (std::size_t i = 0; i < chart_bars; ++i)
            chart.push_back(print_at(start + static_cast<std::int64_t>(i) * 15 * minute));
        for (const auto from : {From::chart, From::own_feed, From::other_symbol})
            ok &= check(first_bar ? "5 with midnight inside the first chart bar"
                                  : "5 with midnight inside a chart bar",
                        "24x7", "15", chart, {request}, from);
    }
    return ok ? 0 : 1;
}
