#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// A request that isn't longer than the chart's bars reads the exchange's own bars
// (strategy_set_native_security_feed). They can end before the chart does, and "from there on the
// chart's own bars tell the days, weeks and months" (docs/pages/mtf.md):
//
//   request.security(syminfo.tickerid, "D", close)
//
// on a chart of days shows each later chart bar itself, and on a chart of weeks the week's last day,
// or with lookahead its first one, made of the run's rows. So the request goes on, without a gap and
// without a day twice in its history, with gaps on as well. Nobody has the official close of these
// later days. On the ones before it lies half a point above that of the rows. The dates and the prices
// are made up. (A live run takes no bars of the exchange.)

namespace {
using namespace pineforge;
using Time = std::int64_t;

constexpr Time minute = 60'000, hour = 60 * minute, day = 24 * hour;
constexpr Time monday = native_calendar::native_civil_days(2030, 1, 14);
constexpr int dates = 20;  // four weeks from Monday to Friday
constexpr Time date_of(int index) { return index < 0 ? monday - 3 : monday + index / 5 * 7 + index % 5; }

// The hours of a trading date, in UTC. A night belongs to the next date that trades, Friday's to Monday.
struct Market {
    const char* hours;
    int night;        // so many bars of an hour from 17:00 of the trading date before,
    int from, until;  // and those on the date itself, or from the evening before it on
    int length() const { return night + until - from; }
    Time opens(int bar) const {
        const int date = bar / length(), n = bar % length();
        return n < night ? date_of(date - 1) * day + (17 + n) * hour
                         : date_of(date) * day + (from + n - night) * hour;
    }
};
constexpr Market day_market{"0900-1500", 0, 9, 15}, night_market{"1700-0100,0900-1500", 8, 9, 15},
                 evening_market{"1800-1700", 0, -6, 17};

// How the bars of the file are stamped. An hour before this evening's opening the day before closes,
// and such a bar is that of the day which opens next, up to the file's last one.
enum Stamped { at_the_opening, at_midnight, an_hour_before };

struct Row {
    const char *name, *input, *chart, *file;
    std::size_t on_file;  // so many bars has the exchange's file
    Stamped stamped = at_the_opening;
    Market market = day_market;
};
const Row rows[]{
    {"days on a chart of days joined from hours", "60", "1D", "1D", 8},
    {"days on a chart of days joined from hours, one bar short", "60", "1D", "1D", dates - 1},
    {"days on a chart of days joined from hours, stamped at midnight", "60", "1D", "1D", 8, at_midnight},
    {"days on a chart of days joined from a night and a day", "60", "1D", "1D", 8, at_the_opening, night_market},
    {"days on a chart of days joined from hours, stamped at the closes before", "60", "1D", "1D", 8, an_hour_before,
     evening_market},
    {"days on a chart of days", "1D", "1D", "1D", 8},
    {"days of a night and a day on a chart of days", "1D", "1D", "1D", 8, at_the_opening, night_market},
    {"days on a chart of days, stamped at the closes before", "1D", "1D", "1D", 8, an_hour_before, evening_market},
    {"days on a chart of days, stamped at the closes before, none missing", "1D", "1D", "1D", dates, an_hour_before,
     evening_market},
    {"days on a chart of weeks joined from hours", "60", "1W", "1D", 8},
    {"days on a chart of weeks joined from hours, up to a Friday", "60", "1W", "1D", 10},
    {"days on a chart of weeks joined from a night and a day", "60", "1W", "1D", 8, at_the_opening, night_market},
    {"days on a chart of weeks joined from days", "1D", "1W", "1D", 8},
    {"weeks on a chart of weeks joined from hours", "60", "1W", "1W", 2},
    {"weeks on a chart of weeks", "1W", "1W", "1W", 2},
    {"hours on a chart of hours", "60", "60", "60", 40},
};

std::vector<Bar> bars_of(const Market& market, const std::string& timeframe) {
    const int size = timeframe == "60" ? 1 : market.length() * (timeframe == "1W" ? 5 : 1);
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

// Each kind of request: without lookahead and with it, then both with gaps.
constexpr int kinds = 4;
constexpr bool ahead(int kind) { return kind % 2 != 0; }

struct Chart final : source::PineStrategyHost {
    const std::string asked;
    std::array<double, kinds> now{};
    std::array<int, kinds> taken{};                // how many whole bars the request's history has
    std::vector<std::array<double, kinds>> shown;  // by chart bar

    explicit Chart(const std::string& timeframe) : asked(timeframe) {}
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (int kind = 0; kind < kinds; ++kind)
            register_security_eval(kind, asked, input_tf_, ahead(kind), kind > 1);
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
    std::vector<Bar> file(requested.begin(), requested.begin() + static_cast<std::ptrdiff_t>(row.on_file));
    for (Bar& bar : file) {
        bar.close += 0.5;
        bar.high = bar.close;
        bar.timestamp -= row.stamped == at_midnight ? bar.timestamp % day : row.stamped == an_hour_before ? hour : 0;
    }
    Chart script(row.file);
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(row.market.hours);
    bool ok = script.set_native_security_feed(row.file, file.data(), static_cast<int>(file.size()));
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
        const std::string request = std::string(ahead(kind) ? " with lookahead" : "") + (kind > 1 ? " and gaps" : "");
        for (std::size_t i = 0; i < chart.size(); ++i) {
            const auto one = i * within + (ahead(kind) ? 0 : within - 1);
            const double want = requested[one].close + (one < row.on_file ? 0.5 : 0);
            if (script.shown[i][at] == want) continue;
            std::cerr << "FAIL " << row.name << request << ": chart bar " << i + 1 << " of " << chart.size()
                      << ", expected " << want << ", got " << script.shown[i][at] << '\n';
            ok = false;
            break;
        }
        // With lookahead the later ones of the last chart bar wait for the next one.
        const auto count = static_cast<int>(requested.size() - (ahead(kind) ? within - 1 : 0));
        if (script.taken[at] == count) continue;
        std::cerr << "FAIL " << row.name << request << ": expected " << count
                  << " whole bars in its history, got " << script.taken[at] << '\n';
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows) ok &= check(row);
    return ok ? 0 : 1;
}
