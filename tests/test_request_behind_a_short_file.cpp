#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// A request that isn't longer than the chart's bars reads the exchange's own bars
// (strategy_set_native_security_feed). They can end before the chart does or begin after it, and
// within the day single ones can be missing (docs/pages/mtf.md):
//
//   request.security(syminfo.tickerid, "D", close)
//
// In these places a chart of days shows each chart bar itself, and a chart of weeks the week's last
// day, or with lookahead its first one, made of the run's rows. So the request goes on, without a gap
// and without a bar twice in its history, with gaps on as well. Nobody has the official close of such
// a bar. On the others it lies half a point above that of the rows.
//
// Nothing is made where the exchange has no bar: of the early and late bars of a chart beside a file of
// the regular hours, and of a day that the exchange joins with the one before it. Nor can anything be
// made without finer rows. There the last value stays, or the gap.
//
// The file itself tells its hours: within the day a bar is missing where the file has one at that time
// on another date. So if an exchange opens earlier from some date on, a chart's early bars before that
// date count as missing, too.
//
// The dates and the prices are made up. (A live run takes no bars of the exchange.)

namespace {
using namespace pineforge;
using Time = std::int64_t;

constexpr Time minute = 60'000, hour = 60 * minute, day = 24 * hour;
constexpr Time monday = native_calendar::native_civil_days(2030, 1, 21);
constexpr int dates = 20;  // four weeks from Monday to Friday, two and two of them together
constexpr Time date_of(int index) { return index < 0 ? monday - 3 : monday + index / 5 * 7 + index % 5; }

// The hours of a trading date, in UTC. A night belongs to the next date that trades, Friday's to Monday.
struct Market {
    const char* hours;
    int night;                       // so many bars of an hour from 17:00 of the trading date before,
    int from, until;                 // and those on the date itself, or from the evening before it on
    int regular = -24, closes = 24;  // the exchange's file has only the hours from and until these
    int length() const { return night + until - from; }
    Time opens(int bar) const {
        const int date = bar / length(), n = bar % length();
        return n < night ? date_of(date - 1) * day + (17 + n) * hour
                         : date_of(date) * day + (from + n - night) * hour;
    }
};
constexpr Market day_market{"0900-1500", 0, 9, 15}, night_market{"1700-0100,0900-1500", 8, 9, 15},
                 evening_market{"1800-1700", 0, -6, 17}, long_market{"0600-1800", 0, 6, 18, 9, 15};

// How the bars of the file are stamped. An hour before this evening's opening the day before closes,
// and such a bar is that of the day which opens next, up to the file's last one.
enum Stamped { at_the_opening, at_midnight, an_hour_before };

constexpr int all = 1'000'000, none = -1;

struct Row {
    const char *name, *input, *chart, *file;
    int from, until;  // these bars has the exchange's file,
    int missing = none;  // but for this one. The day before a missing day holds it, too.
    Market market = day_market;
    Stamped stamped = at_the_opening;
    const char* second = nullptr;  // the timeframe of a second feed beside the chart's own bars
};
const Row rows[]{
    // The file ends before the chart does.
    {"days on a chart of days joined from hours", "60", "1D", "1D", 0, 8},
    {"days on a chart of days joined from hours, one bar short", "60", "1D", "1D", 0, dates - 1},
    {"days on a chart of days joined from hours, stamped at midnight", "60", "1D", "1D", 0, 8, none, day_market,
     at_midnight},
    {"days on a chart of days joined from a night and a day", "60", "1D", "1D", 0, 8, none, night_market},
    {"days on a chart of days joined from hours, stamped at the closes before", "60", "1D", "1D", 0, 8, none,
     evening_market, an_hour_before},
    {"days on a chart of days", "1D", "1D", "1D", 0, 8},
    {"days of a night and a day on a chart of days", "1D", "1D", "1D", 0, 8, none, night_market},
    {"days on a chart of days, stamped at the closes before", "1D", "1D", "1D", 0, 8, none, evening_market,
     an_hour_before},
    {"days on a chart of days, stamped at the closes before, none missing", "1D", "1D", "1D", 0, all, none,
     evening_market, an_hour_before},
    {"days on a chart of weeks joined from hours", "60", "1W", "1D", 0, 8},
    {"days on a chart of weeks joined from hours, up to a Friday", "60", "1W", "1D", 0, 10},
    {"days on a chart of weeks joined from a night and a day", "60", "1W", "1D", 0, 8, none, night_market},
    {"days on a chart of weeks joined from days", "1D", "1W", "1D", 0, 8},
    {"weeks on a chart of weeks joined from hours", "60", "1W", "1W", 0, 2},
    {"weeks on a chart of weeks", "1W", "1W", "1W", 0, 2},
    {"weeks on a chart of two weeks joined from hours", "60", "2W", "1W", 0, 1},
    {"weeks on a chart of two weeks joined from days", "1D", "2W", "1W", 0, 1},
    {"hours on a chart of hours", "60", "60", "60", 0, 40},
    {"hours on a chart of days", "60", "1D", "60", 0, 40},
    {"hours on a chart of weeks", "60", "1W", "60", 0, 40},
    {"two hours on a chart of days", "60", "1D", "120", 0, 25},
    {"hours of a night and a day on a chart of days", "60", "1D", "60", 0, 100, none, night_market},
    {"hours of a second feed on a chart of days", "1D", "1D", "60", 0, 40, none, day_market, at_the_opening, "60"},
    // It begins after the chart.
    {"later days on a chart of days joined from hours", "60", "1D", "1D", 12, all},
    {"later days on a chart of days joined from a night and a day", "60", "1D", "1D", 12, all, none, night_market},
    {"later days on a chart of days", "1D", "1D", "1D", 12, all},
    {"later days on a chart of days, stamped at the closes before", "1D", "1D", "1D", 12, all, none, evening_market,
     an_hour_before},
    {"later days on a chart of weeks joined from hours", "60", "1W", "1D", 12, all},
    {"later days on a chart of weeks joined from hours, stamped at midnight", "60", "1W", "1D", 12, all, none,
     day_market, at_midnight},
    {"later days on a chart of weeks joined from a night and a day", "60", "1W", "1D", 12, all, none, night_market},
    {"later days on a chart of weeks joined from days", "1D", "1W", "1D", 12, all},
    {"later weeks on a chart of weeks joined from hours", "60", "1W", "1W", 2, all},
    {"later weeks on a chart of two weeks joined from hours", "60", "2W", "1W", 3, all},
    {"later weeks on a chart of two weeks joined from days", "1D", "2W", "1W", 3, all},
    {"later hours on a chart of hours", "60", "60", "60", 40, all},
    {"later hours on a chart of days", "60", "1D", "60", 40, all},
    {"later hours of a night and a day on a chart of days", "60", "1D", "60", 100, all, none, night_market},
    // One is missing.
    {"hours on a chart of hours without one", "60", "60", "60", 0, all, 50},
    {"hours on a chart of days without a first one", "60", "1D", "60", 0, all, 48},
    {"hours on a chart of days without a last one", "60", "1D", "60", 0, all, 53},
    {"two hours on a chart of days without one", "60", "1D", "120", 0, all, 26},
    {"hours of a night and a day on a chart of days without one", "60", "1D", "60", 0, all, 91, night_market},
    // Nothing can be missing, or nothing can be made.
    {"days on a chart of weeks, two of them joined", "60", "1W", "1D", 0, all, 9},
    {"days on a chart of weeks joined from days, two of them joined", "1D", "1W", "1D", 0, all, 9},
    {"regular hours on a chart of longer ones", "60", "60", "60", 0, all, none, long_market},
    {"regular hours on a chart of longer ones, up to a day", "60", "60", "60", 0, 96, none, long_market},
    {"regular hours on a chart of days, up to a day and from one on", "60", "1D", "60", 36, 96, none, long_market},
    {"hours on a chart of days without finer rows", "1D", "1D", "60", 20, 40},
};

int length_of(const Market& market, const std::string& timeframe) {
    return timeframe == "60" ? 1 : timeframe == "120" ? 2
        : market.length() * (timeframe == "1W" ? 5 : timeframe == "2W" ? 10 : 1);
}

std::vector<Bar> bars_of(const Market& market, const std::string& timeframe) {
    const int size = length_of(market, timeframe);
    std::vector<Bar> bars;
    for (int n = 0; n < dates * market.length(); ++n) {
        const double price = 100 + n;
        if (n % size == 0) {
            bars.push_back({price, price, price, price, 1, market.opens(n)});
            continue;
        }
        bars.back().high = bars.back().close = price;
        ++bars.back().volume;
    }
    return bars;
}

// The closes that the request reads, by the number of its bar. 0 where it has none.
std::vector<double> closes_of(const Row& row, const std::vector<Bar>& requested, std::vector<Bar>& file) {
    const auto& market = row.market;
    const std::string rows_of = row.second ? row.second : row.input;
    const bool days = length_of(market, row.file) >= market.length();
    const bool made = row.input == std::string(row.chart) ? row.second || row.file == std::string(row.chart)
                                                          : length_of(market, rows_of) <= length_of(market, row.file);
    std::vector<double> closes;
    for (int n = 0; n < static_cast<int>(requested.size()); ++n) {
        Bar bar = requested[static_cast<std::size_t>(n)];
        const int at = days ? market.regular : market.from + n * length_of(market, row.file) % market.length();
        const bool regular = market.night || (at >= market.regular && at < market.closes);
        if (n != row.missing && n >= row.from && n < row.until && regular) {
            bar.high = bar.close += 0.5;
            closes.push_back(bar.close);
            bar.timestamp -= row.stamped == at_midnight ? bar.timestamp % day
                : row.stamped == an_hour_before         ? hour : 0;
            file.push_back(bar);
        } else if (n == row.missing && days) {
            file.back().high = file.back().close = closes.back() = bar.close + 0.5;
            closes.push_back(0);
        } else {
            closes.push_back(regular && made ? bar.close : 0);
        }
    }
    return closes;
}

// Each kind of request: without lookahead and with it, then both with gaps.
constexpr int kinds = 4;
constexpr bool ahead(int kind) { return kind % 2 != 0; }
constexpr bool gaps(int kind) { return kind > 1; }

struct Chart final : source::PineStrategyHost {
    const std::string asked;
    std::array<double, kinds> now{};
    std::array<int, kinds> taken{};                // how many whole bars the request's history has
    std::vector<std::array<double, kinds>> shown;  // by chart bar

    explicit Chart(const std::string& timeframe) : asked(timeframe) {}
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (int kind = 0; kind < kinds; ++kind)
            register_security_eval(kind, asked, input_tf_, ahead(kind), gaps(kind));
    }
    void evaluate_security(int kind, const Bar& bar, bool complete) override {
        const auto at = static_cast<std::size_t>(kind);
        taken[at] += complete;
        if (complete || ahead(kind)) now[at] = bar.close;
    }
    void clear_security(int kind) override { now[static_cast<std::size_t>(kind)] = 0; }
    void on_source_bar(const Bar&) override { shown.push_back(now); }
};

bool check(const Row& row) {
    const auto input = bars_of(row.market, row.input), chart = bars_of(row.market, row.chart),
               requested = bars_of(row.market, row.file);
    std::vector<Bar> file;
    const auto closes = closes_of(row, requested, file);
    Chart script(row.file);
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(row.market.hours);
    bool ok = script.set_native_security_feed(row.file, file.data(), static_cast<int>(file.size()));
    if (row.second) {
        const auto finer = bars_of(row.market, row.second);
        ok = ok && script.set_aux_security_feed(finer.data(), static_cast<int>(finer.size()), row.second);
    }
    if (ok) script.run(input.data(), static_cast<int>(input.size()), row.input, row.chart);
    if (!ok || !script.last_error().empty() || script.shown.size() != chart.size()) {
        std::cerr << "NOT COMPARED " << row.name << ": expected " << chart.size()
                  << " chart bars and no error, got " << script.shown.size() << " and '" << script.last_error()
                  << "'\n";
        return false;
    }
    const auto within = requested.size() / chart.size();  // so many requested bars has a chart bar
    for (int kind = 0; kind < kinds; ++kind) {
        const auto at = static_cast<std::size_t>(kind);
        const auto request = std::string(ahead(kind) ? " with lookahead" : "") + (gaps(kind) ? " and gaps" : "");
        double want = 0;
        int count = 0;
        bool right = true;
        std::size_t next = 0;
        for (std::size_t i = 0; i < chart.size(); ++i) {
            // With lookahead the later ones of a chart bar wait for the next one.
            const auto last = i * within + (ahead(kind) ? 0 : within - 1);
            if (gaps(kind)) want = 0;
            for (; next <= last; ++next) {
                if (closes[next] == 0) continue;
                want = closes[next];
                ++count;
            }
            // Not pinned: a gap with lookahead where no bar opens with the chart bar, but earlier ones come.
            const bool open = kind == kinds - 1 && within > 1 && closes[last] == 0;
            if (!right || open || script.shown[i][at] == want) continue;
            std::cerr << "FAIL " << row.name << request << ": chart bar " << i + 1 << " of " << chart.size()
                      << ", expected " << want << ", got " << script.shown[i][at] << '\n';
            right = false;
        }
        if (script.taken[at] != count) {
            std::cerr << "FAIL " << row.name << request << ": expected " << count
                      << " whole bars in its history, got " << script.taken[at] << '\n';
            right = false;
        }
        ok &= right;
    }
    return ok;
}

// A share can go through a date without a trade in its regular hours and still have a late one, as the
// twelfth and the sixteenth date have here. The exchange gives no day for such a date. So behind its file no
// requested day is made of that bar, and the day before doesn't take it either.
bool late_bar_alone(const char* timeframe, int of_dates) {
    const Market& market = long_market;
    const auto alone = [](int date) { return date == 11 || date == 15; };
    std::vector<Bar> input, file;
    std::vector<double> closes, want;  // of each date's day, and of the one that each chart bar shows
    for (int date = 0; date < dates; ++date) {
        for (int bar = 0; bar < market.length(); ++bar) {
            if (alone(date) && bar + 1 < market.length()) continue;
            const double price = 100 + static_cast<double>(input.size());
            input.push_back({price, price, price, price, 1, market.opens(date * market.length() + bar)});
            const int at = market.from + bar;
            if (date > 8 || at < market.regular || at >= market.closes) continue;
            if (at == market.regular) file.push_back(input.back());
            file.back().high = file.back().close = price + 0.5;
        }
        closes.push_back(date > 8 ? input.back().close : file.back().close);
        if ((date + 1) % of_dates == 0) want.push_back(closes[closes.size() - (alone(date) ? 2 : 1)]);
    }
    Chart script("1D");
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(market.hours);
    const bool ready = script.set_syminfo_string("session_kind", "extended")
        && script.set_syminfo_string("extended_hours", market.hours)
        && script.set_syminfo_string("regular_hours", "0900-1500")
        && script.set_native_security_feed("1D", file.data(), static_cast<int>(file.size()));
    if (ready) script.run(input.data(), static_cast<int>(input.size()), "60", timeframe);
    if (!ready || !script.last_error().empty() || script.shown.size() != want.size()) {
        std::cerr << "NOT COMPARED a late bar alone on a chart of " << timeframe << ": expected " << want.size()
                  << " chart bars and no error, got " << script.shown.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = script.taken[0] == dates - 2;
    if (!ok)
        std::cerr << "FAIL a late bar alone on a chart of " << timeframe << ": expected " << dates - 2
                  << " whole days in the history, got " << script.taken[0] << '\n';
    for (std::size_t i = 0; i < want.size(); ++i) {
        if (script.shown[i][0] == want[i]) continue;
        std::cerr << "FAIL a late bar alone on a chart of " << timeframe << ": chart bar " << i + 1 << " of "
                  << want.size() << ", expected " << want[i] << ", got " << script.shown[i][0] << '\n';
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows) ok &= check(row);
    ok &= late_bar_alone("2D", 2);
    ok &= late_bar_alone("1W", 5);
    return ok ? 0 : 1;
}
