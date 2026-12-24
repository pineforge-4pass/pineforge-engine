#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A run can list a date as off on which the market trades all the same, up to its usual close. By the list that counts
// for the next trading date, and so for the next week. But the week of the exchange's own file can hold it. "A bar on
// file that closes with the last trading of that date ends there without lookahead, and any other one with the day
// before" (docs/pages/mtf.md), "so no script sees a price before its chart has it". Such a week had been over with the
// day before the date, and it showed a price of the date itself.
//
// So without lookahead a request shows the newest bar on file whose last row the chart has. With lookahead the list
// alone says to which week a date belongs, and the request shows the bar of the week in which the chart bar opens.
//
// The last row of the date can close at the price of the day before. Then the bar's high tells whether it holds that
// date. Where the whole date trades at that price alone, nothing tells it, and the bar waits for this date: so it can't
// come too early. Two dates off can follow each other, and the file can hold the first one alone. The k-th row trades
// at k, a quarter of a point up and down. The dates, the hours and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int length = 60;                 // of a row, in minutes
constexpr int last_date = 39, march = 26;  // date 0 is Monday, 3 February 2031, and 1 March is a Saturday

struct Market {
    const char* hours;
    int opens, closes;  // in minutes of the date
};
constexpr Market markets[]{{"0900-1500:23456", 540, 900}, {"1700-1600:23456", -420, 960}};

// Which bar of the file holds the trading on the days off: the one of their own week or month, that one without the
// last of them, or the next one, with the stamp of the first day off or with that of its own first date.
enum class Filed { own, own_without_last, next, next_by_its_date };
constexpr const char* filed_names[]{"their own bar", "their own bar without the last one", "the next bar",
                                    "the next bar, stamped on its own first date"};

constexpr Stamp day_of(int date) { return native_calendar::native_civil_days(2031, 2, 3) + date; }
constexpr Stamp instant(int date, int at) { return (day_of(date) * 1440 + at) * minute; }
std::int32_t written(int date) {
    const auto civil = native_calendar::native_civil_date(day_of(date));
    return static_cast<std::int32_t>(civil.year * 10000 + civil.month * 100 + civil.day);
}

struct Ask {
    char timeframe;    // W or M
    bool ahead, made;  // with lookahead; made by the script while it runs, else known before
};
// Those that are known before the run come first.
constexpr Ask asks[]{{'W', false, false}, {'W', true, false}, {'M', false, false}, {'M', true, false},
                     {'W', false, true},  {'W', true, true},  {'M', false, true},  {'M', true, true}};
constexpr std::size_t known = 4, all = 8;
constexpr int period(char timeframe, int date) { return timeframe == 'W' ? date / 7 : date >= march; }

// The close and the time of the bar that a request shows, 0 where it shows none.
struct Shown {
    double close = 0;
    Stamp opens = 0;
};

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Shown value;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete || cursor.lookahead_on) value = {bar.close, bar.timestamp};
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

// Keeps what each request shows on each chart bar.
struct Script final : source::PineStrategyHost {
    bool makes;  // whether it makes requests while it runs, too
    std::vector<Shown> shown = std::vector<Shown>(all);
    std::vector<std::pair<std::size_t, std::vector<Shown>>> reads;  // with the number of rows up to there

    Script(const char* hours, const char* zone, bool with_made) : makes(with_made) {
        if (makes) runtime_contexts().enable_history();
        set_syminfo_type("futures");
        set_syminfo_timezone(zone);
        set_syminfo_session(hours);
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        // Without the ones that look ahead the engine itself can serve these requests.
        int id = 0;
        for (std::size_t i = 0; i < known; ++i)
            if (makes || !asks[i].ahead)
                register_security_eval(id++, std::string(1, asks[i].timeframe), input_tf_, asks[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto at = static_cast<std::size_t>(makes ? id : 2 * id);
        if (complete || asks[at].ahead) shown[at] = {bar.close, bar.timestamp};
    }
    void on_source_bar(const Bar& bar) override {
        for (std::size_t i = known; makes && i < all; ++i) {
            const std::string timeframe(1, asks[i].timeframe);
            auto& service = runtime_contexts();
            const auto handle = service.get_or_create({100 + i, timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(timeframe, asks[i].ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            shown[i] = dynamic_cast<Made&>(service.published(handle)).value;
        }
        rows += static_cast<std::size_t>(bar.volume);
        reads.emplace_back(rows, shown);
    }

private:
    std::size_t rows = 0;
};

// The weeks or the months of the exchange's file.
struct Filing {
    std::vector<Bar> bars;
    std::vector<int> periods;
    std::vector<Stamp> openings;  // of the first row of each
    std::vector<std::size_t> last_rows;

    // Takes the `count`-th row into the bar of `period`, which has this stamp in the file.
    void take(const Bar& row, std::size_t count, int period, Stamp stamp) {
        if (periods.empty() || periods.back() != period) {
            bars.push_back(row);
            bars.back().timestamp = stamp;
            periods.push_back(period);
            openings.push_back(row.timestamp);
            last_rows.push_back(count);
            return;
        }
        Bar& bar = bars.back();
        bar.high = std::max(bar.high, row.high);
        bar.low = std::min(bar.low, row.low);
        bar.close = row.close;
        bar.volume += row.volume;
        last_rows.back() = count;
    }
};

// Whether the script has run on these rows with both files beside them.
bool runs(Script& script, const std::vector<Bar>& input, const Filing (&files)[2], const std::string& rows,
          const std::string& chart, const std::string& name, bool ready) {
    for (const bool months : {false, true}) {
        const auto& bars = files[months].bars;
        const auto count = static_cast<int>(bars.size());
        ready = script.set_native_security_feed(months ? "M" : "W", bars.data(), count) && ready;
    }
    if (ready) script.run(input.data(), static_cast<int>(input.size()), rows, chart);
    if (ready && script.last_error().empty() && !script.reads.empty()) return true;
    std::cerr << "NOT COMPARED " << name << "expected a run, got " << script.reads.size() << " chart bars, error '"
              << script.last_error() << "'\n";
    return false;
}

// How the days off trade: at prices of their own, up to a close at that of the day before, or at that one alone.
enum class Trades { own, same_close, still };

struct Case {
    const Market& market;
    std::vector<int> off;
    Filed filed;
    bool at_midnight;  // whether the file stamps its bars there, else at the opening
    std::string chart;
    Trades trades = Trades::own;
    bool makes = true;
    bool of_days = false;  // whether each row is a day
};

bool check(const Case& run) {
    const auto is_off = [&](int date) { return std::find(run.off.begin(), run.off.end(), date) != run.off.end(); };
    const auto trading_date = [&](int date) {
        while (date % 7 > 4 || is_off(date)) ++date;
        return date;
    };
    const auto on_file = [&](int date) {
        const bool own = run.filed == Filed::own || (run.filed == Filed::own_without_last && date != run.off.back());
        return own ? date : trading_date(date);
    };
    std::vector<Bar> input;
    std::vector<int> dates;  // for which date each row counts by the list
    Filing files[2];
    double before = 0;  // the last price in front of the days off
    const int width = run.of_days ? run.market.closes - run.market.opens : length;
    for (int date = 0; date <= last_date; ++date) {
        if (date % 7 > 4) continue;
        for (int at = run.market.opens; at < run.market.closes; at += width) {
            const auto price = static_cast<double>(input.size() + 1);
            Bar row{price, price + 0.25, price - 0.25, price, 1, instant(date, at)};
            if (!is_off(date) && date < run.off.front()) before = price;
            if (is_off(date) && run.trades == Trades::still) {
                row = {before, before, before, before, 1, row.timestamp};
            } else if (is_off(date) && run.trades == Trades::same_close && at + width >= run.market.closes) {
                row.close = before;
                row.low = before - 0.25;
            }
            input.push_back(row);
            dates.push_back(trading_date(date));
            const int stamped = run.filed == Filed::next ? date : on_file(date);
            for (const char timeframe : {'W', 'M'})
                files[timeframe == 'M'].take(row, input.size(), period(timeframe, on_file(date)),
                                             instant(stamped, run.at_midnight ? 0 : run.market.opens));
        }
    }
    Script script(run.market.hours, "UTC", run.makes);
    std::string name = std::string("[") + run.market.hours + ", days off";
    bool ready = true;
    for (const int date : run.off) {
        ready = script.add_session_holiday(written(date)) && ready;
        name += ' ' + std::to_string(date);
    }
    name += std::string(" held by ") + filed_names[static_cast<int>(run.filed)]
        + (run.at_midnight ? ", at midnight" : "")
        + (run.trades == Trades::same_close ? ", closing at the price of the day before" : "")
        + (run.trades == Trades::still ? ", all at the price of the day before" : "")
        + (run.makes ? "" : ", known requests alone") + (run.of_days ? ", rows of a day" : "") + ", chart " + run.chart
        + "] ";
    if (!runs(script, input, files, run.of_days ? "D" : std::to_string(length), run.chart, name, ready)) return false;

    bool ok = true;
    for (std::size_t request = 0; request < all; ++request) {
        const Ask& ask = asks[request];
        if (!run.makes && (ask.made || ask.ahead)) continue;
        // In the chart's own timeframe such a request has the chart bar itself.
        if (ask.made && run.chart == std::string("1") + ask.timeframe) continue;
        // Beside rows of a day the stamps on file say it with lookahead.
        if (run.of_days && ask.ahead) continue;
        // The bar behind the one that holds the days off opens with its own first day.
        const bool times = run.filed == Filed::own && !ask.ahead && run.chart.front() != '1';
        const auto& file = files[ask.timeframe == 'M'];
        std::size_t begin = 0;
        for (const auto& [end, shown] : script.reads) {
            // What the last week and its month bring depends on rows that aren't there.
            if (dates[end - 1] > last_date - 5) break;
            Shown expected;
            for (std::size_t i = 0; i < file.bars.size(); ++i)
                if (ask.ahead ? file.periods[i] == period(ask.timeframe, dates[begin]) : file.last_rows[i] <= end)
                    expected = {file.bars[i].close, file.openings[i]};
            begin = end;
            const Shown& got = shown[request];
            if (got.close == expected.close && (!times || got.opens == expected.opens)) continue;
            std::cerr << "FAIL " << name << ask.timeframe << (ask.ahead ? " with lookahead" : "")
                      << (ask.made ? ", made while it runs" : "") << ", on the chart bar that ends with row " << end
                      << ": expected the close " << expected.close << " and the opening " << expected.opens << ", got "
                      << got.close << " and " << got.opens << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}

// Days, weeks and months can all be cut at midnight in UTC, inside the hours. Then a Sunday has a short row of its own,
// the last one of its week. "On a chart of days whose bars and weeks are cut at the same midnight, the stamps tell it,
// also with lookahead" (the same page). So each request goes by the dates of the file, also around a Friday that the
// run lists as off and that trades up to noon, for the Monday by that date's own hours. A month can begin with a
// Saturday, which has no row, or with such a Sunday.
bool cut_at_midnight(int friday) {
    constexpr int last = 179;  // Friday, 1 August
    const auto month_of = [](int date) { return native_calendar::native_civil_date(day_of(date)).month; };
    std::vector<Bar> input;
    std::vector<int> dates;
    Filing files[2];
    for (int date = 0; date <= last; ++date) {
        if (date % 7 == 5) continue;
        const auto price = static_cast<double>(input.size() + 1);
        input.push_back({price, price + 0.25, price - 0.25, price, 1, instant(date, 0)});
        dates.push_back(date);
        const int month = month_of(date);
        files[0].take(input.back(), input.size(), date / 7, instant(date - date % 7, 0));
        files[1].take(input.back(), input.size(), month,
                      native_calendar::native_civil_days(2031, month, 1) * 1440 * minute);
    }
    Script script("1700-1600", "America/Chicago", true);
    const auto name = "[1700-1600 in Chicago, days cut at midnight in UTC, day off " + std::to_string(friday) + "] ";
    const bool ready = script.add_session_holiday(written(friday))
        && script.add_session_correction(written(friday - 1), "1700-1215")
        && script.add_session_correction(written(friday + 3), "1700F4-1200F3,1700-1600");
    if (!runs(script, input, files, "D", "D", name, ready)) return false;

    bool ok = true;
    for (std::size_t request = 0; request < all; ++request) {
        const Ask& ask = asks[request];
        const auto& file = files[ask.timeframe == 'M'];
        for (const auto& [end, shown] : script.reads) {
            const int date = dates[end - 1];
            if (date > last - 5) break;
            const int own = ask.timeframe == 'M' ? month_of(date) : date / 7;
            double expected = 0;
            for (std::size_t i = 0; i < file.bars.size(); ++i)
                if (ask.ahead ? file.periods[i] == own : file.last_rows[i] <= end) expected = file.bars[i].close;
            if (shown[request].close == expected) continue;
            std::cerr << "FAIL " << name << ask.timeframe << (ask.ahead ? " with lookahead" : "")
                      << (ask.made ? ", made while it runs" : "") << ", on date " << date << ": expected the close "
                      << expected << ", got " << shown[request].close << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}

// The days alone can be cut at that midnight, while the weeks and months on file have whole sessions. Then a row can
// hold the end of one session and the first hours of the next one, as that of a Sunday and that of the date in front of
// the day off do. Or a file stamps its days where the first hour trades, behind the opening. A chart of weeks or months
// that the run joins from such days opens its next bar with the day off, and in the chart's own timeframe a request
// shows the newest bar on file whose last hour the chart has, too. One that is made while the script runs can have the
// chart bar itself or come later, but it has no price from behind the chart bar either. The days off end a week here,
// or a month with a Friday, so nothing trades behind them in their last row. Each hour trades at its number. Or the
// prices go up and down, so that the close of one day lies between the low and the high of the next one. All of this
// goes for a chart that the run joins from the hours, too.
enum class Rows { days_at_midnight, days_behind_opening, hours };
constexpr const char* row_names[]{"days cut at midnight in UTC", "days stamped behind their opening",
                                  "rows of an hour"};
struct Cut {
    const char *zone, *hours;
    int opens, closes, behind_utc;  // in hours of the date
    Rows rows;
};
constexpr Cut cuts[]{{"Etc/GMT+5", "1700-1700", -7, 17, 5, Rows::days_at_midnight},
                     {"Etc/GMT+6", "1700-1600", -7, 16, 6, Rows::days_at_midnight},
                     {"Etc/GMT+5", "0930-1600", 10, 16, 5, Rows::days_behind_opening},
                     {"Etc/GMT+5", "1800-1700:23456", -6, 17, 5, Rows::hours},
                     {"Etc/GMT+6", "1700-1600", -7, 16, 6, Rows::hours},
                     {"Etc/GMT+5", "0900-1600", 9, 16, 5, Rows::hours}};

bool beside_cut_days(const Cut& cut, char unit, const std::vector<int>& off, Filed filed, bool overlap) {
    constexpr int last = 130;  // Friday, 13 June
    constexpr Stamp whole_day = 1440 * minute;
    const auto is_off = [&](int date) { return std::find(off.begin(), off.end(), date) != off.end(); };
    const auto trading_date = [&](int date) {
        while (date % 7 > 4 || is_off(date)) ++date;
        return date;
    };
    const auto opening = [&](int date, int at) { return instant(date, (at + cut.behind_utc) * 60); };
    Filing input, files[2];
    std::size_t hours = 0;
    for (int date = 0; date <= last; ++date) {
        if (date % 7 > 4) continue;
        for (int at = cut.opens; at < cut.closes; ++at) {
            ++hours;
            // No two hours have the same price.
            const double price = static_cast<double>(overlap ? 100 + hours * 37 % 50 : hours)
                + (overlap ? static_cast<double>(hours) / 4096 : 0);
            const Stamp ms = opening(date, at), midnight = ms - ms % whole_day;
            const Bar row{price, price + 0.25, price - 0.25, price, 1, ms};
            const bool at_midnight = cut.rows == Rows::days_at_midnight;
            const int its_row = cut.rows == Rows::hours ? static_cast<int>(hours)
                : at_midnight ? static_cast<int>(midnight / whole_day) : date;
            input.take(row, hours, its_row, at_midnight ? midnight : ms);
            const int held = filed == Filed::own ? date : trading_date(date);
            const int stamped = filed == Filed::next ? date : held;
            files[0].take(row, hours, held / 7, opening(stamped, cut.opens));
            files[1].take(row, hours, native_calendar::native_civil_date(day_of(held)).month,
                          opening(stamped, cut.opens));
        }
    }
    const std::string chart = std::string("1") + unit;
    std::string name = std::string("[") + cut.hours + ", " + row_names[static_cast<int>(cut.rows)] + ", days off";
    Script script(cut.hours, cut.zone, true);
    bool ready = true;
    for (const int date : off) {
        ready = script.add_session_holiday(written(date)) && ready;
        name += ' ' + std::to_string(date);
    }
    name += std::string(" held by ") + filed_names[static_cast<int>(filed)]
        + (overlap ? ", days that overlap in their prices" : "") + ", chart " + chart + "] ";
    if (!runs(script, input.bars, files, cut.rows == Rows::hours ? "60" : "D", chart, name, ready)) return false;

    bool ok = true;
    const auto& file = files[unit == 'M'];
    for (std::size_t request = 0; request < all; ++request) {
        const Ask& ask = asks[request];
        if (ask.timeframe != unit || ask.ahead) continue;
        // The first chart bar can hold a Sunday alone, and what the last one brings depends on rows that aren't there.
        for (std::size_t at = 1; at + 1 < script.reads.size(); ++at) {
            const auto end = script.reads[at].first;
            const double got = script.reads[at].second[request].close;
            double expected = 0;
            bool had = got == 0;  // whether the chart has had this price at a close
            for (std::size_t i = 0; i < file.bars.size() && file.last_rows[i] <= end; ++i) {
                expected = file.bars[i].close;
                had = had || got == expected;
            }
            const auto its = std::find(input.last_rows.begin(), input.last_rows.end(), end) - input.last_rows.begin();
            had = had || got == input.bars[static_cast<std::size_t>(its)].close;
            if (ask.made ? had : got == expected) continue;
            std::cerr << "FAIL " << name << unit << (ask.made ? ", made while it runs" : "")
                      << ", on the chart bar that ends with hour " << end << ": expected the close " << expected
                      << ", got " << got << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    // A Friday, one that ends its week and its month, the same with the Thursday before it, and a Wednesday.
    const std::vector<std::vector<int>> days_off{{11}, {25}, {24, 25}, {23}};
    for (const Market& market : markets) {
        for (const auto& off : days_off)
            for (const Filed filed : {Filed::own, Filed::own_without_last, Filed::next, Filed::next_by_its_date}) {
                if (filed == Filed::own_without_last && off.size() < 2) continue;
                for (const bool at_midnight : {false, true}) {
                    if (at_midnight && filed == Filed::next) continue;  // midnight of a day off names the next date
                    for (const char* chart : {"60", "240", "D", "1W", "1M"})
                        ok &= check({market, off, filed, at_midnight, chart});
                    if (filed == Filed::own)
                        ok &= check({market, off, filed, at_midnight, "D", Trades::own, true, true});
                }
                if (filed == Filed::own || filed == Filed::own_without_last)
                    ok &= check({market, off, filed, false, "60", Trades::own, false});
            }
        for (const char* chart : {"60", "D"}) {
            for (const Filed filed : {Filed::own, Filed::next, Filed::next_by_its_date})
                ok &= check({market, {25}, filed, false, chart, Trades::same_close});
            ok &= check({market, {25}, Filed::own, false, chart, Trades::still});
        }
    }
    for (const int friday : {11, 25}) ok &= cut_at_midnight(friday);
    // A Friday, the Thursday before it as well, and the last date of May.
    const std::vector<std::pair<char, std::vector<int>>> ends{{'W', {11}}, {'W', {10, 11}}, {'M', {116}}};
    for (const Cut& cut : cuts)
        for (const auto& [unit, off] : ends)
            for (const Filed filed : {Filed::own, Filed::next, Filed::next_by_its_date})
                for (const bool overlap : {false, true}) ok &= beside_cut_days(cut, unit, off, filed, overlap);
    return ok ? 0 : 1;
}
