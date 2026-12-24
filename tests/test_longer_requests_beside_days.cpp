#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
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

// A week doesn't end with the month, and neither do three or five trading days. So the chart's own bars don't tell
// where a requested month begins and ends, but the days beside them do. A request has to say the same then as in a run
// that joins the chart from these days. As recorded on TradingView for "5D", "7D" and "14D" on a chart of weeks, a
// chart bar shows with lookahead the requested bar that holds its first day, to the end of that, and without it the
// last one that is over with its last day. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int year, int month, int day) { return native_calendar::native_civil_days(year, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0

struct Market {
    const char* hours;
    int opens, closes;  // in minutes from the midnight that begins the date
};
constexpr Market markets[]{{"0930-1600", 570, 960}, {"1800-1700:23456", -360, 1020}};

// Both years begin on a weekend, so their first week and their first trading day are the same everywhere.
constexpr int first_year = 2022, last_year = 2023;
const std::vector<Stamp> days_off{
    on(2022, 2, 14), on(2022, 3, 16), on(2022, 4, 15), on(2022, 6, 6), on(2022, 8, 31), on(2022, 10, 3),
    on(2022, 11, 24), on(2022, 11, 25), on(2023, 2, 28), on(2023, 5, 1), on(2023, 5, 31), on(2023, 9, 28),
    on(2023, 11, 23), on(2023, 11, 24)};

// The dates that trade, and the number of a date among those of its year.
struct Dates {
    std::vector<Stamp> all;
    std::vector<int> in_year;
    Dates() {
        for (int year = first_year; year <= last_year; ++year) {
            int number = 0;
            for (Stamp date = on(year, 1, 1); date < on(year + 1, 1, 1); ++date) {
                if (weekday(date) > 4 || std::count(days_off.begin(), days_off.end(), date)) continue;
                all.push_back(date);
                in_year.push_back(number++);
            }
        }
    }
};
const Dates dates;

// The bar of a timeframe that holds the date at this place: the places of its first and its last date.
struct Span {
    std::size_t first, last;
};
Span bar_with(const std::string& timeframe, std::size_t at) {
    const int count = std::stoi(timeframe);
    const auto key = [&](std::size_t place) -> std::pair<int, Stamp> {
        const auto date = native_calendar::native_civil_date(dates.all[place]);
        if (timeframe.back() == 'M') return {date.year, (date.month - 1) / count};
        if (timeframe.back() == 'D') return {date.year, dates.in_year[place] / count};
        const Stamp begins = on(date.year, 1, 1), first_monday = begins + (7 - weekday(begins)) % 7;
        return {date.year, (dates.all[place] - first_monday) / 7 / count};
    };
    Span bar{at, at};
    while (bar.first > 0 && key(bar.first - 1) == key(at)) --bar.first;
    while (bar.last + 1 < dates.all.size() && key(bar.last + 1) == key(at)) ++bar.last;
    return bar;
}

double price(std::size_t place) { return 100 + static_cast<double>(place); }

struct Shown {
    Stamp time = std::numeric_limits<Stamp>::min();
    double close = std::numeric_limits<double>::quiet_NaN(), before = close;
    void take(const Bar& bar) {
        if (bar.timestamp != time) {
            before = close;
            time = bar.timestamp;
        }
        close = bar.close;
    }
};
bool same(double a, double b) { return a == b || (std::isnan(a) && std::isnan(b)); }

struct Request {
    std::string timeframe;
    bool ahead;
};

class Script final : public source::PineStrategyHost {
public:
    // By the chart bar: the requests that are known before the run, then the same ones made in it.
    std::vector<std::vector<Shown>> read;

    Script(const std::vector<Request>& list, const std::vector<Bar>& rows)
        : requests_(list), rows_(rows), current_(list.size()), selected_(list.size()) {
        runtime_contexts().enable_history();
    }

private:
    struct InRun {
        source::PineRuntimeSecurityCursor cursor;
        std::uint64_t next = 0;
        Shown shown{};
    };
    const std::vector<Request>& requests_;
    const std::vector<Bar>& rows_;
    std::vector<Shown> current_, selected_;
    std::vector<InRun> in_run_;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < requests_.size(); ++i)
            register_security_eval(static_cast<int>(i), requests_[i].timeframe, input_tf_, requests_[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool) override {
        const auto at = static_cast<std::size_t>(id);
        current_[at].take(bar);
        if (current_request_delivery(id).eligible) selected_[at] = current_[at];
    }
    void clear_security(int id) override { current_[static_cast<std::size_t>(id)] = {}; }
    void on_source_bar(const Bar&) override {
        auto said = current_;
        for (std::size_t i = 0; i < said.size(); ++i)
            if (current_request_read(static_cast<int>(i)).action == source::PineRequestReadAction::Selected)
                said[i] = selected_[i];
        if (in_run_.empty()) {
            in_run_.reserve(requests_.size());
            for (const auto& request : requests_)
                in_run_.push_back({make_runtime_security_cursor(request.timeframe, request.ahead, false, false)});
        }
        const auto given = runtime_security_frontier();
        for (auto& request : in_run_) {
            const auto take = [&](const Bar& bar, bool) { request.shown.take(bar); };
            for (; request.next < std::min<std::uint64_t>(given, rows_.size()); ++request.next)
                request.cursor.feed({rows_[request.next], request.next, request.next + 1}, take, [] {});
            request.cursor.feed({{}, given, given, false}, take, [] {});
            said.push_back(request.shown);
        }
        read.push_back(said);
    }
};

std::string day(Stamp ms) {
    if (ms == std::numeric_limits<Stamp>::min()) return "none";
    const auto minutes = ms / minute, of_day = minutes % 1440;
    const auto date = native_calendar::native_civil_date(minutes / 1440);
    return std::to_string(date.year) + '-' + std::to_string(date.month) + '-' + std::to_string(date.day) + ' '
        + std::to_string(of_day / 60) + (of_day % 60 < 10 ? ":0" : ":") + std::to_string(of_day % 60);
}

std::string text(const Shown& shown) {
    return "the bar of " + day(shown.time) + " at " + std::to_string(shown.close) + ", before it "
        + std::to_string(shown.before);
}

// The days beside the chart can begin on a Monday in June, or end on the Friday before. A week without them has only
// its own bar. They can also go on behind the chart's last week, which ends in the middle of a month: no chart bar
// knows them then. Or the chart's last week is still forming. The month ends inside it, and the weeks before don't
// know its days. A chart that is joined from its days can have hours beside them, too, and its own bars handed in.
enum class Way { joined, beside, beside_from_june, beside_until_june, beside_and_behind, beside_forming,
                 hours_and_bars, hours };
const std::vector<std::pair<Way, const char*>> way_names{
    {Way::joined, "joined from its days"}, {Way::beside, "its own bars and the days"},
    {Way::hours_and_bars, "joined from its days, with hours beside them and its own bars"},
    {Way::hours, "joined from its days, with hours beside them"},
    {Way::beside_from_june, "its own bars and the days from June on"},
    {Way::beside_until_june, "its own bars and the days up to June"},
    {Way::beside_and_behind, "its own bars, and the days go on behind them"},
    {Way::beside_forming, "its own bars and the days, the last bar still forming"}};

std::size_t first_from(Stamp date) {
    return static_cast<std::size_t>(std::lower_bound(dates.all.begin(), dates.all.end(), date) - dates.all.begin());
}

bool check(const Market& market, Way way, const std::string& chart, const std::vector<std::string>& timeframes) {
    const auto opening = [&](std::size_t place) { return (dates.all[place] * 1440 + market.opens) * minute; };
    const Stamp behind = way == Way::beside_and_behind ? on(2023, 6, 17)
        : way == Way::beside_forming ? on(2023, 9, 2) : on(last_year + 1, 1, 1);
    const std::size_t end = bar_with(chart, first_from(behind) - 1).last + 1;  // of the chart, a whole bar
    std::vector<Bar> days, hours, bars;
    std::vector<Span> spans;  // of the chart bars
    for (std::size_t at = 0; at < dates.all.size(); ++at) {
        const double paid = price(at);
        days.push_back({paid - 0.25, paid + 1, paid - 1, paid, 1, opening(at)});
        for (int from_open = 0; from_open < market.closes - market.opens; from_open += 60) {
            const double close = from_open + 60 < market.closes - market.opens ? paid - 0.25 : paid;
            hours.push_back({paid - 0.25, paid + 1, paid - 1, close, 1, opening(at) + from_open * minute});
        }
        if (at >= end) continue;
        if (spans.empty() || spans.back().last < at) {
            spans.push_back(bar_with(chart, at));
            bars.push_back(days.back());
        }
        bars.back().high = std::max(bars.back().high, days.back().high);
        bars.back().low = std::min(bars.back().low, days.back().low);
        bars.back().close = paid;
    }
    const std::size_t june = first_from(on(2022, 6, 13)), from = way == Way::beside_from_june ? june : 0;
    const std::size_t until = way == Way::beside_until_june ? june
        : way == Way::beside_and_behind ? days.size() : end;
    std::vector<Request> requests;
    for (const auto& timeframe : timeframes)
        for (const bool ahead : {true, false}) requests.push_back({timeframe, ahead});

    const bool with_hours = way == Way::hours_and_bars || way == Way::hours;
    const bool joined = way == Way::joined || with_hours;
    const auto& rows = joined ? days : bars;
    Script script(requests, rows);
    script.set_syminfo_type("stock");
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(market.hours);
    const std::vector<Bar> beside = with_hours ? hours
        : std::vector<Bar>(days.begin() + static_cast<std::ptrdiff_t>(from),
                           days.begin() + static_cast<std::ptrdiff_t>(until));
    const char* const beside_tf = with_hours ? "60" : "1D";
    const auto named = std::find_if(way_names.begin(), way_names.end(),
                                    [&](const auto& one) { return one.first == way; });
    const std::string name = std::string("[") + market.hours + ", chart of " + chart + ", " + named->second + "] ";
    if ((way != Way::joined
         && !script.set_aux_security_feed(beside.data(), static_cast<int>(beside.size()), beside_tf))
        || (way == Way::hours_and_bars && !script.set_chart_bars(bars.data(), static_cast<int>(bars.size())))
        || (way == Way::beside_forming && !script.set_realtime_tail(true, 0))) {
        std::cerr << "NOT COMPARED " << name << "the rows beside the chart or the forming bar were refused\n";
        return false;
    }
    script.run(rows.data(), static_cast<int>(rows.size()), joined ? "1D" : chart, chart);
    if (script.last_run_status() || !script.last_error().empty() || script.read.size() != spans.size()) {
        std::cerr << "NOT COMPARED " << name << "expected " << spans.size() << " chart bars without an error, got "
                  << script.read.size() << ", '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < 2 * requests.size(); ++i) {
        const auto& request = requests[i % requests.size()];
        int wrong = 0, asked = 0;
        std::string first;
        for (std::size_t bar = 0; bar < spans.size(); ++bar) {
            Shown want;
            const bool last = bar + 1 == spans.size(), forming = way == Way::beside_forming;
            const Span at = bar_with(request.timeframe, request.ahead ? spans[bar].first : spans[bar].last);
            // Without lookahead it has to be over by the chart bar's end. A forming bar has none yet.
            const bool over = request.ahead || at.last <= spans[bar].last;
            if (forming && last && !request.ahead && at.last == spans[bar].last) continue;
            if (over || at.first > 0) {
                const Span shown = over ? at : bar_with(request.timeframe, at.first - 1);
                // With lookahead it goes as far as the chart does, and up to a forming bar in front of that.
                const std::size_t known = forming && !last ? spans.back().first : end;
                want.time = opening(shown.first);
                want.close = price(std::min(shown.last, known - 1));
                if (shown.first > 0) want.before = price(shown.first - 1);
                if (shown.last < from || (shown.first > 0 && shown.first - 1 < from)) continue;
                if (way == Way::beside_until_june && shown.last >= until) continue;
            }
            const auto& got = script.read[bar][i];
            ++asked;
            if (got.time == want.time && same(got.close, want.close) && same(got.before, want.before)) continue;
            if (!wrong++) first = "the chart bar of " + day(opening(spans[bar].first)) + ": expected " + text(want)
                                + ", got " + text(got);
        }
        if (!wrong) continue;
        ok = false;
        std::cerr << "FAIL " << name << '"' << request.timeframe << '"' << (request.ahead ? " with" : " without")
                  << " lookahead" << (i < requests.size() ? "" : ", made during the run") << ": " << wrong << " of "
                  << asked << " chart bars, first " << first << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    const std::vector<std::string> on_weeks{"1M", "3M", "12M", "2W", "14D", "7D", "5D"};
    bool ok = true;
    for (const auto& market : markets) {
        for (const Way way : {Way::joined, Way::beside, Way::hours_and_bars, Way::hours}) {
            ok = check(market, way, "1W", on_weeks) && ok;
            ok = check(market, way, "3D", {"1W", "1M", "5D"}) && ok;
            ok = check(market, way, "5D", {"1W", "1M", "3M", "8D"}) && ok;
        }
        for (const Way way : {Way::beside_from_june, Way::beside_until_june})
            ok = check(market, way, "1W", {"1M", "3M", "12M"}) && ok;
        for (const Way way : {Way::beside_and_behind, Way::beside_forming}) {
            ok = check(market, way, "1W", on_weeks) && ok;
            ok = check(market, way, "3D", {"1W", "1M", "5D"}) && ok;
        }
    }
    return ok ? 0 : 1;
}
