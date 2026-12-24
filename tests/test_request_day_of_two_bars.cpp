// A trading day that holds two bars of a chart in minutes.
//
//   [t, c] = request.security(syminfo.tickerid, "1D", [time, close])
//
// On a chart of 1440 minutes a day is not always one bar: the trading of a holiday counts
// for the day after it, and a session with two parts has one bar for each part. The request
// reads the whole day, dated by its first bar. With lookahead both bars read it. Without
// lookahead the second bar does, and the first one still reads the day before. This holds for
// a second bar that the day cuts short, too, also when the run has hourly bars.
//
// Weeks and months hold whole trading days. The bar of a Friday off counts for Monday, so with
// "1W" it opens the next week, and with "1M" it can open the next month. The week before ends
// with Thursday's bar, and the new one counts once.
//
// The rule was recorded on TradingView, in a week with such a holiday, on days of two bars in a
// session with two parts, and in the number of weeks over two such Fridays. The month and the
// chart of 900 minutes have no recording and follow it. All dates and prices here are made up.
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;

constexpr std::int64_t minute = 60'000;
constexpr std::int64_t hour = 60 * minute;

// An instant in UTC.
std::int64_t at(int year, int month, int number, int hours, int minutes = 0) {
    return native_calendar::native_civil_days(year, month, number) * 24 * hour + hours * hour + minutes * minute;
}

struct Row {
    const char* name;
    const char* chart;  // the chart's timeframe
    const char* zone;
    const char* session;
    int holiday;        // a listed date, 0 without one
    std::vector<std::int64_t> opens;
    std::vector<int> days;   // the trading day of each chart bar, or its week or month
    std::vector<int> hours;  // how many hourly bars it holds
    const char* request = "1D";
    bool joined = false;  // the run makes the chart's bars of hourly ones
};

// The last two choose their timeframe while the script runs.
enum Site { Off, On, ChosenOff, ChosenOn, Sites };
constexpr const char* site_names[] = {"without lookahead", "with lookahead", "chosen, without lookahead",
                                      "chosen, with lookahead"};
using Shown = std::array<std::optional<Bar>, Sites>;

struct Host final : source::PineStrategyHost {
    Host(const char* request, bool with_lookahead, bool choosing)
        : asked(request), ahead(with_lookahead), chooses(choosing) {}

    const std::string asked;  // the requested timeframe
    const bool ahead, chooses;
    Shown now;
    std::vector<Shown> seen;  // by chart bar
    std::array<std::optional<source::PineRuntimeSecurityCursor>, Sites> cursors;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(Off, asked, input_tf_, false, false);
        if (ahead) register_security_eval(On, asked, input_tf_, true, false);
    }
    void evaluate_security(int site, const Bar& bar, bool complete) override {
        if (complete || site == On) now[static_cast<std::size_t>(site)] = bar;
    }
    void on_source_bar(const Bar& bar) override {
        if (chooses) choose(ChosenOff, bar);
        if (chooses && ahead) choose(ChosenOn, bar);
        seen.push_back(now);
    }
    void choose(Site site, const Bar& bar) {
        auto& cursor = cursors[site];
        if (!cursor) cursor.emplace(make_runtime_security_cursor(asked, site == ChosenOn, false, false));
        const auto index = static_cast<std::uint64_t>(seen.size());
        cursor->feed({bar, index, index + 1}, [&](const Bar& requested, bool) { now[site] = requested; }, [] {});
    }
};

std::vector<Bar> chart_of(const Row& row) {
    std::vector<Bar> bars;
    for (const auto open : row.opens) {
        const double price = 100 + static_cast<double>(bars.size() * 37 % 50);
        bars.push_back({price, price + 3, price - 2, price + 1, 100, open});
    }
    return bars;
}

// Hourly bars from chart bar `first` on, which together give the chart's bars.
std::vector<Bar> hours_of(const Row& row, const std::vector<Bar>& chart, std::size_t first) {
    std::vector<Bar> bars;
    for (std::size_t i = first; i < chart.size(); ++i) {
        Bar bar = chart[i];
        bar.volume -= row.hours[i] - 1;
        bars.push_back(bar);
        for (int k = 1; k < row.hours[i]; ++k)
            bars.push_back({bar.close, bar.close, bar.close, bar.close, 1, bar.timestamp + k * hour});
    }
    return bars;
}

// A list of the days, each from its first chart bar to the end of its last one.
SessionDates days_of(const Row& row) {
    SessionDates dates;
    std::size_t first = 0;
    for (std::size_t i = 0; i < row.opens.size(); ++i) {
        if (i + 1 < row.opens.size() && row.days[i + 1] == row.days[i]) continue;
        dates.emplace_back(row.opens[first], row.opens[i] + row.hours[i] * hour);
        first = i + 1;
    }
    return dates;
}

// What chart bar `i` reads: its whole day, week or month, or without lookahead the last one
// that has ended. Nothing stands for na.
std::optional<Bar> expected(const Row& row, const std::vector<Bar>& chart, std::size_t i, bool ahead) {
    const bool ends = i + 1 == chart.size() || row.days[i + 1] != row.days[i];
    const int number = ahead || ends ? row.days[i] : row.days[i] - 1;
    std::optional<Bar> whole;
    for (std::size_t k = 0; k < chart.size(); ++k) {
        if (row.days[k] != number) continue;
        if (!whole) {
            whole = chart[k];
            continue;
        }
        whole->high = std::max(whole->high, chart[k].high);
        whole->low = std::min(whole->low, chart[k].low);
        whole->close = chart[k].close;
        whole->volume += chart[k].volume;
    }
    return whole;
}

bool same(const std::optional<Bar>& a, const std::optional<Bar>& b) {
    if (!a || !b) return !a && !b;
    return a->timestamp == b->timestamp && a->open == b->open && a->high == b->high && a->low == b->low
        && a->close == b->close && a->volume == b->volume;
}

std::string text(const std::optional<Bar>& bar, std::int64_t start) {
    if (!bar) return "na";
    char line[160];
    std::snprintf(line, sizeof line, "hour %lld: %g %g %g %g, volume %g",
                  static_cast<long long>((bar->timestamp - start) / hour), bar->open, bar->high, bar->low,
                  bar->close, bar->volume);
    return line;
}

// `finer`: the run also has hourly bars, from this chart bar on. `listed`: and a list of its days.
bool matches(const Row& row, bool ahead, std::optional<std::size_t> finer = std::nullopt, bool listed = false) {
    const auto chart = chart_of(row);
    const auto rows = row.joined ? hours_of(row, chart, 0) : chart;
    Host host(row.request, ahead, !row.joined);
    host.set_syminfo_timezone(row.zone);
    host.set_syminfo_session(row.session);
    host.set_syminfo_type("futures");
    bool ready = row.holiday == 0 || host.add_session_holiday(row.holiday);
    if (finer) {
        const auto hours = hours_of(row, chart, *finer);
        ready = ready && host.set_aux_security_feed(hours.data(), static_cast<int>(hours.size()), "60");
    }
    if (listed) ready = ready && host.set_symbol_calendar(days_of(row));
    if (ready) host.run(rows.data(), static_cast<int>(rows.size()), row.joined ? "60" : row.chart, row.chart);
    const char* const more = listed ? ", hourly bars and listed days"
        : finer ? (*finer ? ", hourly bars from the third bar on" : ", hourly bars")
        : ahead ? "" : ", none with lookahead";
    if (host.seen.size() != chart.size() || !host.last_error().empty()) {
        std::fprintf(stderr, "NOT COMPARED %s%s: expected %zu chart bars and no error, got %zu and '%s'\n",
                     row.name, more, chart.size(), host.seen.size(), host.last_error().c_str());
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < chart.size(); ++i) {
        for (const Site site : {Off, On, ChosenOff, ChosenOn}) {
            const bool looks_ahead = site == On || site == ChosenOn;
            if ((looks_ahead && !ahead) || (site >= ChosenOff && !host.chooses)) continue;
            const auto want = expected(row, chart, i, looks_ahead);
            const auto& got = host.seen[i][site];
            if (same(want, got)) continue;
            const auto start = chart.front().timestamp;
            std::fprintf(stderr, "FAIL %s%s, %s, chart bar %zu: expected %s, got %s\n", row.name, more,
                         site_names[site], i, text(want, start).c_str(), text(got, start).c_str());
            ok = false;
        }
    }
    return ok;
}

}  // namespace

int main() {
    // The holiday is Thursday, 24 January. Its bar opens on Wednesday evening.
    const Row holiday{"a holiday counts for the day after it", "1440", "America/Chicago", "1700-1600", 20300124,
                      {at(2030, 1, 20, 23), at(2030, 1, 21, 23), at(2030, 1, 22, 23), at(2030, 1, 23, 23),
                       at(2030, 1, 24, 23), at(2030, 1, 27, 23), at(2030, 1, 28, 23)},
                      {0, 1, 2, 3, 3, 4, 5}, {23, 23, 23, 19, 23, 23, 23}};
    // The night part opens at 15:00 of the zone, 07:00 UTC, the day part at 08:45, 00:45 UTC.
    const Row parts{"a session with two parts", "1440", "Etc/GMT-8", "1500-0500,0845-1345", 0,
                    {at(2030, 6, 3, 7), at(2030, 6, 4, 0, 45), at(2030, 6, 4, 7), at(2030, 6, 5, 0, 45),
                     at(2030, 6, 5, 7), at(2030, 6, 6, 0, 45)},
                    {0, 0, 1, 1, 2, 2}, {14, 5, 14, 5, 14, 5}};
    const Row shorter{"a chart of 900 minutes", "900", "UTC", "24x7", 0,
                      {at(2026, 11, 23, 0), at(2026, 11, 23, 15), at(2026, 11, 24, 0), at(2026, 11, 24, 15),
                       at(2026, 11, 25, 0), at(2026, 11, 25, 15)},
                      {0, 0, 1, 1, 2, 2}, {15, 9, 15, 9, 15, 9}};
    // Friday, 14 June, is off. Its bar opens on Thursday evening.
    const Row week{"a week that begins on a holiday", "1440", "America/Chicago", "1700-1600", 20300614,
                   {at(2030, 6, 9, 22), at(2030, 6, 10, 22), at(2030, 6, 11, 22), at(2030, 6, 12, 22),
                    at(2030, 6, 13, 22), at(2030, 6, 16, 22), at(2030, 6, 17, 22), at(2030, 6, 18, 22),
                    at(2030, 6, 19, 22), at(2030, 6, 20, 22)},
                   {0, 0, 0, 0, 1, 1, 1, 1, 1, 1}, {23, 23, 23, 23, 19, 23, 23, 23, 23, 23}, "1W"};
    // July and August, with Friday, 31 July, off. No bar opens on a Friday or a Saturday evening.
    const Row month = [] {
        Row row{"a month that begins on a holiday", "1440", "America/Chicago", "1700-1600", 20260731,
                {}, {}, {}, "1M"};
        const auto august = at(2026, 7, 30, 22);
        for (auto open = at(2026, 6, 30, 22); open <= at(2026, 8, 30, 22); open += 24 * hour) {
            if ((open / (24 * hour) + 4) % 7 > 4) continue;  // 0 is a Sunday
            row.opens.push_back(open);
            row.days.push_back(open < august ? 0 : 1);
            row.hours.push_back(open == august ? 19 : 23);
        }
        return row;
    }();
    // Friday, 3 April, is off, or it has no bar and no list says why. In both cases the night before it,
    // on Thursday evening, counts for Monday, and so it opens the next week. That was recorded on
    // TradingView for a holiday, by day and by week (the test of a night leg's trading day).
    // `trades`: it is off and trades all the same, and so does its own evening. All of that counts for Monday.
    const auto night = [](const char* name, int day_off, const char* request, bool joined, bool trades = false) {
        Row row{name, "240", "Etc/GMT-8", "1500-0500,0845-1345", day_off, {}, {}, {}, request, joined};
        const bool weeks = request == std::string("1W");
        int number = 0;
        const auto add = [&](int day, int minutes, int hours) {  // by the clock of the zone, from 27 March on
            row.opens.push_back(at(2026, 3, 27, 24 * day - 8, minutes));
            row.days.push_back(!weeks ? number : number < 4 ? 0 : 1);
            row.hours.push_back(hours);
        };
        // The evening that opens each trading day, and its date: from Monday, 30 March, to Thursday, 2 April,
        // and from Monday, 6 April, to Friday, 10 April.
        constexpr std::pair<int, int> trading[]{{0, 3}, {3, 4}, {4, 5}, {5, 6}, {6, 10}, {10, 11},
                                                {11, 12}, {12, 13}, {13, 14}};
        for (const auto& [evening, date] : trading) {
            for (const int opens : {900, 1140, 1380}) add(evening, opens, 4);
            add(evening, 1620, 2);
            if (trades && date == 10) {
                add(7, 525, 4);
                add(7, 765, 1);
                for (const int opens : {900, 1140, 1380}) add(7, opens, 4);
                add(7, 1620, 2);
            }
            add(date, 525, 4);
            add(date, 765, 1);
            ++number;
        }
        return row;
    };
    const Row own_bars = night("a night before a Friday off", 20260403, "1D", false);
    const Row hourly_bars = night("a night before a Friday off, the chart made of hourly bars", 20260403,
                                  "1D", true);
    const Row unlisted = night("a night before a Friday without a bar", 0, "1D", false);
    const Row unlisted_hours = night("a night before a Friday without a bar, the chart made of hourly bars", 0,
                                     "1D", true);
    const Row unlisted_week = night("a week that begins with such a night", 0, "1W", false);
    const Row traded = night("a Friday off that trades", 20260403, "1D", false, true);
    const Row traded_week = night("a week that begins with a Friday off that trades", 20260403, "1W", false, true);
    const Row traded_week_hours = night("a week that begins with a Friday off that trades, the chart made of hourly bars",
                                        20260403, "1W", true, true);
    bool ok = true;
    for (const Row* row : {&holiday, &parts, &shorter, &week, &month, &own_bars, &hourly_bars, &unlisted,
                           &unlisted_hours, &unlisted_week, &traded, &traded_week, &traded_week_hours})
        for (const bool ahead : {false, true}) ok &= matches(*row, ahead);
    // Before the hourly bars begin, a chart bar stands in for them.
    ok &= matches(holiday, true, 2);
    // The next day opens before the second bar's width is over.
    ok &= matches(parts, false, 0);
    ok &= matches(shorter, false, 0);
    ok &= matches(shorter, false, 0, true);
    for (const Row* row : {&week, &month})
        for (const bool ahead : {false, true}) ok &= matches(*row, ahead, 0);
    return ok ? 0 : 1;
}
