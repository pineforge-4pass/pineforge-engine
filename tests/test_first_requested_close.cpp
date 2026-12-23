#include <pineforge/na.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using Millis = std::int64_t;
constexpr Millis minute = 60'000, slot = 15 * minute, day = 1440 * minute;
constexpr Millis month_open = 90 * day;  // Wednesday, first of a 30-day month.
constexpr Millis morning = (10 * 60 + 45) * minute, evening = (19 * 60 + 45) * minute;
constexpr char daytime[] = "1045-1245:23456";
constexpr char continuous[] = "1945-1945:23456";
constexpr char with_break[] = "1945-1815:23456";
// Every kind of symbol. The last one isn't given.
constexpr const char* kinds[]{"stock", "futures", "index", "fund", "forex", "cfd", "crypto", ""};
using Bars = std::vector<Bar>;
using Days = std::vector<std::pair<Millis, Millis>>;

void append(Bars& bars, Millis open, int slots) {
    for (int i = 0; i < slots; ++i) {
        const double price = 37.25 + bars.size();
        bars.push_back({price, price, price, price, 1, open + i * slot});
    }
}

struct Read { Millis time; double close; };
class RequestedClose final : public source::PineStrategyHost {
public:
    explicit RequestedClose(const char* request) : request_(request) {}
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, request_, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) close_ = bar.close;
    }
    void on_source_bar(const Bar& bar) override { reads.push_back({bar.timestamp, close_}); }
    std::vector<Read> reads;
private:
    const char* request_;
    double close_ = na<double>();
};

// End one chart bar after the first expected delivery. Distinct closes
// distinguish a delayed partial bucket from the next whole bucket.
bool first_close(const std::string& row, const char* type, const char* session, const char* request,
                 const Bars& bars, std::size_t delivery, const Days& days = {}) {
    if (bars.size() != delivery + 2) {
        std::cerr << row << " NOT COMPARED: expected input bars " << delivery + 2
                  << ", actual " << bars.size() << '\n';
        std::exit(2);
    }
    RequestedClose host(request);
    host.set_syminfo_string("tickerid", "INVENTED:PAPER_LANTERN");
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_type(type);
    host.set_syminfo_session(session);
    if (!days.empty() && !host.set_symbol_calendar(days)) {
        std::cerr << row << " NOT COMPARED: expected " << days.size()
                  << " dated days, actual calendar refused\n";
        std::exit(2);
    }
    const char* const chart = bars[1].timestamp - bars[0].timestamp < day ? "15" : "D";
    host.run(bars.data(), static_cast<int>(bars.size()), chart, chart);
    if (host.last_run_status() != 0 || !host.last_error().empty() || host.reads.size() != bars.size()) {
        std::cerr << row << " NOT COMPARED: expected status=0 error='' chart bars=" << bars.size()
                  << ", actual status=" << host.last_run_status() << " error='" << host.last_error()
                  << "' chart bars=" << host.reads.size() << '\n';
        std::exit(2);
    }
    for (std::size_t i = 0; i < bars.size(); ++i) {
        if (host.reads[i].time != bars[i].timestamp) {
            std::cerr << row << " NOT COMPARED: chart bar " << i << " expected time="
                      << bars[i].timestamp << ", actual " << host.reads[i].time << '\n';
            std::exit(2);
        }
        const double expected = i < delivery ? na<double>() : bars[delivery].close;
        const double actual = host.reads[i].close;
        if (is_na(expected) ? is_na(actual) : expected == actual) continue;
        std::cerr << row << " FAIL: chart bar " << i << " expected close=" << expected
                  << ", actual " << actual << '\n';
        return false;
    }
    return true;
}

bool window_close(const std::string& row, const char* type, const char* session, const char* tf,
                  const Bars& all, std::size_t first, std::size_t next, const Days& days = {}) {
    Bars chart;
    for (auto i = first; i <= next && i < all.size(); ++i) chart.push_back(all[i]);
    return first_close(row, type, session, tf, chart, next - first - 1, days);
}

int midweek_closes() {
    constexpr int daily_slots = day / slot, four_hours = 4 * 60 * minute / slot;
    int failures = 0;
    Bars all_day;
    constexpr int until_next_monday = 4 * daily_slots;
    append(all_day, month_open + day, until_next_monday + 7 * daily_slots + 1);
    failures += !window_close("midweek midnight day", "crypto", "24x7", "D",
                              all_day, 0, daily_slots);
    failures += !window_close("midweek midnight week", "crypto", "24x7", "W",
                              all_day, 0, until_next_monday + 7 * daily_slots);
    failures += !window_close("midweek midnight four hours", "crypto", "24x7", "240",
                              all_day, 0, four_hours);
    Bars nights;
    append(nights, month_open - day + evening, 2 * daily_slots + 1);
    // The evening open falls on the first chart date.
    failures += !window_close("part of an evening day", "forex", continuous, "D",
                              nights, 5, daily_slots);
    failures += !window_close("part of an evening four hours", "forex", continuous, "240",
                              nights, 5, four_hours);
    // Measured on TradingView (2026-12-11): midnight falls inside both periods.
    failures += !window_close("evening day from midnight", "forex", continuous, "D",
                              nights, 17, 2 * daily_slots);
    failures += !window_close("evening four hours from midnight", "forex", continuous, "240",
                              nights, 17, 3 * four_hours);
    return failures;
}

int same_chart_closes() {
    const Millis monday = month_open + (30 + 31) * day;
    constexpr int per_day = 8, hour = 4, week = 5 * per_day, month = 22 * per_day;
    Bars bars;
    for (int d = 0; d < 64; ++d)
        if (d % 7 < 5) append(bars, monday + d * day + morning, per_day);
    int failures = 0;
    struct Cell { const char* tf; int next; };
    const Cell cells[] = {{"D", per_day}, {"60", hour}, {"W", week}, {"M", month}};
    for (const auto type : kinds) {
        for (const auto& cell : cells) {
            const auto name = std::string(type) + " " + cell.tf;
            failures += !window_close(name + " at open", type, daytime, cell.tf, bars, 0, cell.next);
            // The missing quarter and the first print share a UTC date.
            failures += !window_close(name + " inside", type, daytime, cell.tf, bars, 1, cell.next);
        }
        // Measured on TradingView (2026-12-12): a later date excludes
        // the opening week and month. Measured for crypto, futures, a metal
        // and a stock; the other types follow the same rule. The next month
        // has 23 weekdays.
        failures += !window_close(std::string(type) + " week from Tuesday", type, daytime,
                                  "W", bars, per_day, 2 * week);
        failures += !window_close(std::string(type) + " month from Tuesday", type, daytime,
                                  "M", bars, per_day, month + 23 * per_day);
    }
    return failures;
}

// A day a bar, from a Thursday on that is the second date of its month.
int daily_chart_closes() {
    constexpr std::size_t second_monday = 7, second_month = 42;  // from the first bar
    int failures = 0;
    for (const bool nights : {false, true}) {
        Bars bars;
        for (int d = 1; d < 62; ++d)
            if ((2 + d) % 7 < 5) append(bars, month_open + d * day + (nights ? evening - day : morning), 1);
        const char* const hours = nights ? continuous : daytime;
        for (const auto type : kinds) {
            const auto name = "'" + std::string(type) + (nights ? "' by night" : "' by day");
            // Measured on TradingView (2026-12-11): the week that the first bar lies in is absent up
            // to its own last bar. The first close comes with the last bar of the week after it. The
            // month follows the same rule, and so does every kind.
            failures += !window_close(name + " week, daily chart", type, hours, "W", bars, 0, second_monday);
            failures += !window_close(name + " month, daily chart", type, hours, "M", bars, 0, second_month);
        }
    }
    return failures;
}

int evening_closes() {
    const Millis sunday = month_open - 3 * day + evening;
    constexpr int interrupted = (day - 90 * minute) / slot, full = day / slot;
    Bars paused, unbroken;
    Days days;
    for (int w = 0; w < 2; ++w) {
        for (int d = 0; d < 5; ++d) {
            const auto open = sunday + (7 * w + d) * day;
            append(paused, open, interrupted);
            append(unbroken, open, full);
            days.emplace_back(open, open + interrupted * slot);
        }
    }
    const auto next_week = sunday + 14 * day;
    append(paused, next_week, 1);
    append(unbroken, next_week, 1);
    days.emplace_back(next_week, next_week + interrupted * slot);

    const int tuesday = 2 * interrupted, four_hours = 4 * 60 * minute / slot;
    int failures = 0;
    // The break precedes the first open on this date.
    failures += !window_close("daily break day", "futures", with_break, "D",
                              paused, tuesday + 5, tuesday + interrupted);
    failures += !window_close("daily break four hours", "futures", with_break, "240",
                              paused, tuesday + 5, tuesday + four_hours);
    failures += !window_close("daily break week", "futures", with_break, "W",
                              paused, tuesday + 5, 10 * interrupted);
    failures += !window_close("part of an evening week", "forex", continuous, "W",
                              unbroken, 2 * full + 5, 10 * full);
    // Measured on TradingView (2026-12-11): the day and four-hour
    // period in progress at midnight are absent after a break too.
    failures += !window_close("break day from midnight", "futures", with_break, "D",
                              paused, tuesday + 17, tuesday + 2 * interrupted);
    failures += !window_close("break four hours from midnight", "futures", with_break, "240",
                              paused, tuesday + 17, tuesday + 3 * four_hours);
    // Measured on TradingView (2026-12-11): a dated day spanning a
    // closure can open before the data start. The fixed cell opens on return.
    for (const bool earlier : {false, true}) {
        Days calendar = days;
        if (earlier) calendar.front().first -= 3 * day;
        const std::string start = earlier ? "inside dated" : "at dated";
        failures += !window_close(start + " day", "futures", with_break, "D", paused, 0,
                                  (earlier ? 2 : 1) * interrupted, calendar);
        failures += !window_close(start + " week", "futures", with_break, "W", paused, 0,
                                  (earlier ? 10 : 5) * interrupted, calendar);
        failures += !window_close(start + " four hours", "futures", with_break, "240",
                                  paused, 0, four_hours, calendar);
    }
    return failures;
}
}  // namespace

int main() {
    int failures = 0;
    Bars partial;
    constexpr Millis early = (6 * 60 + 15) * minute, night = (18 * 60 + 45) * minute;
    append(partial, month_open + early, 20);
    append(partial, month_open + night, 32);
    append(partial, month_open + day + early, 20);
    append(partial, month_open + day + night, 1);
    failures += !first_close("partial two-window day", "stock", "1845-0245,0615-1115", "D",
                             partial, 20 + 32 + 20 - 1);

    Bars day_hour, night_hour;
    append(day_hour, month_open + morning, 5);
    append(night_hour, month_open + evening, 5);
    failures += !first_close("daytime hour", "stock", daytime, "60", day_hour, 3);
    failures += !first_close("continuous hour", "forex", continuous, "60", night_hour, 3);
    failures += !first_close("hour after the break", "futures", with_break, "60", night_hour, 3);

    Bars stock_day, continuous_day;
    append(stock_day, month_open + morning, 8);
    append(stock_day, month_open + day + morning, 1);
    append(continuous_day, month_open + evening, 97);
    failures += !first_close("daytime day", "stock", daytime, "D", stock_day, 7);
    failures += !first_close("continuous day", "forex", continuous, "D", continuous_day, 95);

    Bars month;
    for (int d = 0; d < 30; ++d) {
        if ((2 + d) % 7 < 5) append(month, month_open + d * day + morning, 8);
    }
    append(month, month_open + 30 * day + morning, 1);
    failures += !first_close("daytime month", "stock", daytime, "M", month, 22 * 8 - 1);
    failures += midweek_closes();
    failures += same_chart_closes();
    failures += daily_chart_closes();
    failures += evening_closes();
    return failures != 0;
}
