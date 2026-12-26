// "The run names every such date for which the file has no bar, once (days_missing_in_daily_file), and with it the date
// in front if the bar of that one can hold both" (docs/pages/mtf.md). Hundreds of made-up daily files of an exchange
// pass over days off on which something trades, up to noon or in the night in front of them alone, and have lost rows
// of trading days. Each of these dates is named, and as many as the file has bars too few: with bars that are stamped
// where a day off opens, at their usual openings, with their dates or at their closes, and with prices of the
// exchange's own, too. Only of a file at its closes whose prices don't tell that nothing is said.
//
// No value hangs on it: over nine months with a new year's week off and a storm, on hours with a night apart from the
// day, a run shows the same on each bar as one whose user has said that the market has no day off. That one is silent.
// The dates are those of one year of such a market, and every price is made up.
#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/timeframe.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <map>
#include <random>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
constexpr Stamp minute = 60'000;
constexpr int row_lasts = 60;  // minutes

struct Part {
    int from, until;  // in minutes from midnight of the date
};
struct Market {
    const char *hours, *zone;
    int ahead_of_utc;  // in minutes
    std::vector<Part> parts;
};
const Market of_one_part{"1700-1600:23456", "Etc/GMT+6", -360, {{-420, 960}}},
    night_apart{"1500-0500,0845-1345:23456", "Asia/Taipei", 480, {{-540, 300}, {525, 825}}};
// What came on a date. Only a trading day has a row on file, if this hasn't lost it.
enum class Came { trading_day, day_alone, lost, up_to_noon, night_alone, nothing };
using Year = std::map<Stamp, Came>;  // those that aren't ordinary trading days
enum class Stamps { where_it_opens, usual_openings, dates, closes };
constexpr const char* stamped[]{"where a day off opens", "at the usual openings", "with dates", "at the closes"};

constexpr Stamp on(int year, int month, int day) { return native_calendar::native_civil_days(year, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
std::int32_t number(Stamp date) {
    const auto day = native_calendar::native_civil_date(date);
    return static_cast<std::int32_t>(day.year * 10000 + day.month * 100 + day.day);
}
Came what_came(const Year& year, Stamp date) {
    const auto one = year.find(date);
    return one == year.end() ? Came::trading_day : one->second;
}

struct Data {
    std::vector<Bar> rows, days;
};
// `first_trade`: a date whose bar has another stamp than the others, that of the first row it holds.
Data data(const Market& market, Stamp first, Stamp last, const Year& year, Stamps stamps, bool own_prices,
          unsigned seed, Stamp first_trade = 0) {
    std::mt19937 chance(seed);
    const auto up_to = [&](int n) { return static_cast<int>(chance() % static_cast<unsigned>(n + 1)); };
    Data all;
    std::size_t held = 0;  // the first row that no bar holds so far
    double price = 4000;
    for (Stamp date = first; date <= last; ++date) {
        const auto came = what_came(year, date);
        if (weekday(date) > 4 || came == Came::nothing) continue;
        // A night apart from the day is Friday's evening for a Monday.
        const auto midnight_of = [&](std::size_t part) {
            const bool friday = market.parts.size() > 1 && part == 0 && weekday(date) == 0;
            return ((friday ? date - 2 : date) * 1440 - market.ahead_of_utc) * minute;
        };
        for (std::size_t part = 0; part < market.parts.size(); ++part) {
            const bool night = market.parts.size() > 1 && part == 0;
            if (came == (night ? Came::day_alone : Came::night_alone)) continue;
            const int ends = came == Came::up_to_noon ? 720 : 1440;
            for (int at = market.parts[part].from; at < std::min(market.parts[part].until, ends); at += row_lasts) {
                const double open = price, close = price += up_to(24) - 12;
                all.rows.push_back({open, std::max(open, close) + up_to(4), std::min(open, close) - up_to(4), close,
                                    static_cast<double>(1 + up_to(90)), midnight_of(part) + at * minute});
            }
        }
        if (came == Came::up_to_noon || came == Came::night_alone) continue;
        Bar bar = all.rows[held];
        for (auto row = held + 1; row < all.rows.size(); ++row) {
            bar.high = std::max(bar.high, all.rows[row].high);
            bar.low = std::min(bar.low, all.rows[row].low);
            bar.close = all.rows[row].close;
            bar.volume += all.rows[row].volume;
        }
        if (stamps == Stamps::usual_openings) bar.timestamp = midnight_of(0) + market.parts.front().from * minute;
        if (stamps == Stamps::dates) bar.timestamp = (date * 1440 - market.ahead_of_utc) * minute;
        if (stamps == Stamps::closes) bar.timestamp = midnight_of(1) + market.parts.back().until * minute;
        if (date == first_trade) bar.timestamp = all.rows[held].timestamp;
        held = all.rows.size();
        for (double* const one : {&bar.open, &bar.high, &bar.low, &bar.close})
            if (own_prices) *one += 0.25 * (1 + up_to(6));
        bar.high = std::max({bar.high, bar.open, bar.close});
        bar.low = std::min({bar.low, bar.open, bar.close});
        if (came != Came::lost) all.days.push_back(bar);
    }
    return all;
}

int failed = 0;
void expect(bool holds, const std::string& what) {
    if (holds) return;
    ++failed;
    std::cerr << "FAIL " << what << '\n';
}

void names_each_date(const Market& market, Stamps stamps, bool own_prices, unsigned seed) {
    std::mt19937 chance(seed);
    const auto up_to = [&](int n) { return static_cast<int>(chance() % static_cast<unsigned>(n + 1)); };
    const Stamp first = on(2030, 1, 7), last = first + 7 * 11 + 4;  // from a Monday to a Friday
    // Now and then two or three of them stand side by side.
    Year year;
    for (Stamp date = first + 7; date < last - 4; ++date) {
        if (weekday(date) > 4 || up_to(5)) continue;
        const Came some[]{Came::lost, Came::up_to_noon, Came::nothing, Came::night_alone};
        year[date] = some[up_to(market.parts.size() > 1 ? 3 : 2)];
    }
    const auto all = data(market, first, last, year, stamps, own_prices, seed);
    const internal::FinerBars rows{all.rows.data(), all.rows.size(), row_lasts * minute, internal::RowStamps::plain};
    const auto got = internal::dates_without_bar(all.days, rows, market.zone, market.hours, "");
    std::vector<std::int32_t> named = got.untold, wanted;
    for (const auto& [date, in_front] : got.in_front) named.push_back(in_front);
    std::string passed;
    for (const auto& [date, came] : year) {
        if (came == Came::nothing) continue;
        wanted.push_back(number(date));
        if (std::find(named.begin(), named.end(), wanted.back()) == named.end())
            passed += " passes over " + std::to_string(wanted.back()) + ';';
    }
    const auto name = std::string(market.hours) + ", stamped " + stamped[static_cast<int>(stamps)]
        + (own_prices ? ", with prices of its own" : "") + ", seed " + std::to_string(seed) + ':';
    // Where no price tells that the bars stand at their closes nothing is said at all.
    if (own_prices && stamps == Stamps::closes && named.empty()) return;
    expect(passed.empty() && got.untold.size() == wanted.size(),
           name + passed + " says " + std::to_string(got.untold.size()) + " bars too few, there are "
               + std::to_string(wanted.size()));
}

// Each without lookahead and with it, by its time and its close. Behind them come the script's words for its own days.
constexpr const char* asked[]{"2D", "D", "W", "M"};
constexpr int requests = 8, values = 2 * requests + 5;
struct Script final : source::PineStrategyHost {
    using Values = std::array<double, values>;
    std::vector<Values> reads;

    Script(const Market& market, bool none_off) {
        set_syminfo_type("futures");
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        if (none_off) set_syminfo_metadata("no_days_off", 1);
    }
    bool play(const Data& all, const char* chart) {
        if (!set_native_security_feed("1D", all.days.data(), static_cast<int>(all.days.size()))) return false;
        run(all.rows.data(), static_cast<int>(all.rows.size()), "60", chart);
        if (last_error().empty() && !reads.empty()) return true;
        std::cerr << "NOT PLAYED: '" << last_error() << "'\n";
        return false;
    }
    std::string said() { return strategy_get_run_warnings(static_cast<BacktestEngine*>(this)); }

private:
    Values now_{};

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (int id = 0; id < requests; ++id)
            register_security_eval(id, asked[id / 2], input_tf_, id % 2 != 0, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (!complete && id % 2 == 0) return;
        now_[static_cast<std::size_t>(2 * id)] = static_cast<double>(bar.timestamp);
        now_[static_cast<std::size_t>(2 * id + 1)] = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        const Stamp own[]{pine_time(bar.timestamp, "D", "", "", script_tf_, zone, hours),
                          pine_time_close(bar.timestamp, "D", "", "", script_tf_, zone, hours),
                          pine_time(bar.timestamp, "W", "", "", script_tf_, zone, hours),
                          pine_time_close(bar.timestamp, "M", "", "", script_tf_, zone, hours),
                          pine_time_tradingday_calendar(bar.timestamp)};
        for (std::size_t i = 0; i < std::size(own); ++i) now_[2 * requests + i] = static_cast<double>(own[i]);
        reads.push_back(now_);
    }
};

// The night in front of the new year's week traded, and that of the storm's first day. Behind both the market opened
// again in the morning. So two dates have rows and no bar on file.
void changes_no_value() {
    constexpr Stamp new_year = on(2024, 2, 15);
    Year year{{on(2024, 2, 6), Came::night_alone}, {new_year, Came::day_alone},
              {on(2024, 10, 2), Came::night_alone}, {on(2024, 10, 4), Came::day_alone}};
    for (const Stamp date : {on(2024, 2, 7), on(2024, 2, 8), on(2024, 2, 9), on(2024, 2, 12), on(2024, 2, 13),
                             on(2024, 2, 14), on(2024, 2, 28), on(2024, 4, 4), on(2024, 4, 5), on(2024, 5, 1),
                             on(2024, 6, 10), on(2024, 7, 24), on(2024, 7, 25), on(2024, 9, 17), on(2024, 10, 3),
                             on(2024, 10, 10)})
        year[date] = Came::nothing;
    for (const auto stamps : {Stamps::where_it_opens, Stamps::usual_openings, Stamps::dates, Stamps::closes})
        for (const bool own_prices : {false, true})
            for (const bool at_first_trade : {false, true})
                for (const char* const chart : {"60", "1D"}) {
                    if (own_prices && stamps == Stamps::closes) continue;
                    if (at_first_trade && stamps != Stamps::usual_openings) continue;
                    const auto all = data(night_apart, on(2024, 1, 2), on(2024, 10, 18), year, stamps, own_prices, 7,
                                          at_first_trade ? new_year : 0);
                    const auto name = std::string("a chart of ") + chart + " beside days "
                        + stamped[static_cast<int>(stamps)] + (own_prices ? ", with prices of their own" : "")
                        + (at_first_trade ? ", the new year's first one at its first trade" : "");
                    Script script(night_apart, false), none_off(night_apart, true);
                    if (!script.play(all, chart) || !none_off.play(all, chart)) return void(++failed);
                    expect(script.reads == none_off.reads, name + ": the word changes a value");
                    const auto said = script.said();
                    expect(said.find("\"code\":\"days_missing_in_daily_file\"") != said.npos
                               && said.find("\"dates\":\"2024-02-06, 2024-10-02\",\"days\":2,") != said.npos
                               && said.find("\"dates_in_doubt\":[20240206,20241002]") != said.npos,
                           name + ", names the two nights, got " + said);
                    expect(none_off.said().find("daily_file") == std::string::npos,
                           name + ", with an empty list, got " + none_off.said());
                    Script named(night_apart, false);
                    (void)named.add_session_holiday(20240206);
                    expect(named.play(all, chart) && named.said().find("daily_file") == std::string::npos,
                           name + ", with a day off of the user's own, got " + named.said());
                }
}
}  // namespace

int main() {
    unsigned seed = 0;
    for (const auto* const market : {&of_one_part, &night_apart})
        for (const auto stamps : {Stamps::where_it_opens, Stamps::usual_openings, Stamps::dates, Stamps::closes})
            for (const bool own_prices : {false, true})
                for (int file = 0; file < 25; ++file) names_each_date(*market, stamps, own_prices, ++seed);
    changes_no_value();
    if (failed) return 1;
    std::cout << "Each date without a bar on file is named, and no value hangs on it.\n";
    return 0;
}
