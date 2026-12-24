#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// A chart can have a few bars behind the early close of a listed day, while the usual hours
// still run. Recorded on TradingView, on 15 minutes in New York: such a bar is in the market
// and has no day. time("D"), time_close("D") and time_tradingday are na there and no first or
// last flag is on, but the periods of two to five days go on. The next day has its date, its
// opening and its flags; only timeframe.change("D") is false on its first bar, because the bar
// before has no day. Hours with a night go by the same rule. "For time_close a bar behind such a
// close ends as on a usual day" (docs/pages/timeframes.md), the chart's own bar and one of 45, 60
// or 240 minutes. The dates, hours and prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int width = 15;

// July 2031 in New York, four hours behind UTC. The 16th is a Wednesday.
constexpr Stamp date_of(int day) { return native_calendar::native_civil_days(2031, 7, day) * 1440 * minute; }
constexpr Stamp at(int day, int minutes) { return date_of(day) + (240 + minutes) * minute; }
constexpr int dates[]{16, 17, 18, 21, 22};
constexpr int friday = 18, monday = 21;

// In minutes from midnight of the trading date: 16:00, and Friday's 13:00.
constexpr int closes = 960, early_close = 780;
// The bars behind it: at 13:00, at 14:00 and at 15:45, the last one of the usual hours.
constexpr int behind[]{780, 840, 945};

struct Market {
    const char* name;
    const char* hours;
    const char* on_friday;
    int opens;
};
constexpr Market by_day{"by day", "0930-1600", "0930-1300", 570};
constexpr Market with_a_night{"with a night", "1700-1600", "1700-1300", -420};

// Periods of several days count the weekdays from 1 January, a Wednesday. Through 15 July
// there are 28 weeks of five, so the 16th is number 141 and Monday the 14th number 139.
int number_of(int day) { return 141 + day - 16 - (day >= monday ? 2 : 0); }
int day_of(int number) { return 14 + (number - 139) + (number - 139) / 5 * 2; }

constexpr const char* periods[]{"D", "2D", "3D", "4D", "5D"};
constexpr int period_count = 5;
// Lengths within the day, the chart's own first.
constexpr int lengths[]{width, 45, 60, 240};
constexpr int length_count = 4;

// What a script reads on one bar.
struct Look {
    Stamp bar = 0;
    Stamp date = 0;                                      // time_tradingday
    Stamp opens[period_count]{}, ends[period_count]{};  // time() and time_close()
    Stamp own_end = 0, within[length_count]{};          // time_close, and with a timeframe within the day
    bool changed[period_count]{};                        // timeframe.change()
    std::string flags;  // isfirstbar, islastbar, the same two with _regular, ismarket
};

class Reader final : public source::PineStrategyHost {
public:
    std::vector<Look> looks;

    explicit Reader(const Market& market) {
        set_syminfo_timezone("America/New_York");
        set_syminfo_session(market.hours);
    }

private:
    void on_source_bar(const Bar& bar) override {
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session, &chart = session_timeframe();
        const auto time = bar.timestamp;
        Look look;
        look.bar = time;
        look.date = pine_time_tradingday_calendar(time);
        for (int i = 0; i < period_count; ++i) {
            look.opens[i] = pine_time(time, periods[i], "", "", chart, zone, hours);
            look.ends[i] = pine_time_close(time, periods[i], "", "", chart, zone, hours);
            look.changed[i] = !looks.empty() && tf_change(looks.back().bar, time, periods[i], zone, hours);
        }
        look.own_end = time_close();
        for (int i = 0; i < length_count; ++i)
            look.within[i] = pine_time_close(time, std::to_string(lengths[i]), "", "", chart, zone, hours);
        for (const bool flag : {bool(session_isfirstbar_), bool(session_islastbar_),
                                bool(session_isfirstbar_regular_), bool(session_islastbar_regular_),
                                bool(session_ismarket_)})
            look.flags += flag ? '1' : '0';
        looks.push_back(look);
    }
};

// Flat bars of volume 1. The price counts them.
Bar bar_at(Stamp time, std::size_t before) {
    const double price = 100 + static_cast<double>(before);
    return {price, price, price, price, 1, time};
}

// All bars at once, or live behind the first `known` ones.
bool play(Reader& host, const std::vector<Bar>& bars, const char* timeframe, std::size_t known) {
    if (!known) {
        host.run(bars.data(), static_cast<int>(bars.size()), timeframe, timeframe);
        return true;
    }
    bool taken = host.stream_begin(bars.data(), static_cast<int>(known), timeframe, timeframe);
    for (auto i = known; taken && i < bars.size(); ++i) taken = host.stream_push_bar(bars[i]);
    return taken && host.stream_end(false);
}

bool ran(const std::string& name, const Reader& host, bool ready, std::size_t bars) {
    if (ready && !host.last_run_status() && host.last_error().empty() && host.looks.size() == bars) return true;
    std::cerr << "NOT COMPARED " << name << ": expected " << bars << " bars without an error, got "
              << host.looks.size() << ", '" << host.last_error() << "'\n";
    return false;
}

bool check(const Market& market, bool listed, bool live) {
    const auto name = std::string(market.name) + (listed ? "" : ", no list") + (live ? ", live" : "");
    struct Place {
        int day, at;
        bool starts, ends, behind;
    };
    std::vector<Place> places;
    std::size_t first_day = 0;  // its bars, which a live run knows from its start
    for (const int day : dates) {
        const int end = day == friday ? early_close : closes;
        for (int time = market.opens; time < end; time += width)
            places.push_back({day, time, time == market.opens, time + width == end, false});
        if (day == friday)
            for (const int time : behind) places.push_back({day, time, false, false, true});
        if (!first_day) first_day = places.size();
    }
    std::vector<Bar> bars;
    for (const auto& place : places) bars.push_back(bar_at(at(place.day, place.at), bars.size()));

    Reader host(market);
    const bool ready = (!listed || host.add_session_correction(20310718, market.on_friday))
        && play(host, bars, "15", live ? first_day : 0);
    if (!ran(name, host, ready, bars.size())) return false;

    bool ok = true;
    for (std::size_t bar = 0; bar < places.size(); ++bar) {
        const auto& place = places[bar];
        const auto& look = host.looks[bar];
        const auto compare = [&](const std::string& what, const auto& want, const auto& got) {
            if (want == got) return;
            std::cerr << "FAIL " << name << ": " << what << " on the " << place.day << ". at " << place.at / 60 << ':'
                      << (place.at + 1440) % 60 << ": expected " << want << ", got " << got << '\n';
            ok = false;
        };
        const bool no_day = listed && place.behind;
        compare("time_tradingday", no_day ? na<Stamp>() : date_of(place.day), look.date);
        const int number = number_of(place.day);
        for (int i = 0; i < period_count; ++i) {
            // Without a list only the day is compared: the bars behind 13:00 are its own.
            if (!listed && i > 0) break;
            const std::string period = periods[i];
            const int days = i + 1, first = number - (number - 1) % days;
            const auto opens = i == 0 && no_day ? na<Stamp>() : at(day_of(first), market.opens);
            const auto ends = i > 0 ? at(day_of(first + days), market.opens)
                : no_day ? na<Stamp>() : at(place.day, listed && place.day == friday ? early_close : closes);
            const bool begins = bar > 0 && place.starts && first == number;
            compare("time(\"" + period + "\")", opens, look.opens[i]);
            compare("time_close(\"" + period + "\")", ends, look.ends[i]);
            compare("timeframe.change(\"" + period + "\")", begins && !(listed && i == 0 && place.day == monday),
                    look.changed[i]);
        }
        for (int i = 0; i < length_count; ++i) {
            const int grid_end = market.opens + ((place.at - market.opens) / lengths[i] + 1) * lengths[i];
            const bool cut = listed && place.day == friday && !place.behind;
            const auto ends = at(place.day, std::min(grid_end, cut ? early_close : closes));
            compare("time_close(\"" + std::to_string(lengths[i]) + "\")", ends, look.within[i]);
            if (i == 0) compare("time_close", ends, look.own_end);
        }
        const std::string flags = place.starts ? "10101" : place.ends ? "01011" : "00001";
        if (listed) compare("the flags", flags, look.flags);
    }
    return ok;
}

// A bar of 60 minutes can open in a break of the hours, such as the one of 12:00, and trade behind it.
// Recorded for a share whose hours have a break (tests/fixtures/session_windows of version 1.16.0): it is in
// the market, too.
// So all of these bars are, also on the Friday whose own hours end before the break.
bool bars_from_a_break(bool live) {
    constexpr Market split{"with a break", "0900-1130U1230-1500", "0900-1130", 540};
    const auto name = std::string("60 minutes, ") + split.name + (live ? ", live" : "");
    std::vector<Bar> bars;
    std::size_t first_day = 0;
    for (const int day : dates) {
        for (int time = split.opens; time < 900; time += 60) bars.push_back(bar_at(at(day, time), bars.size()));
        if (!first_day) first_day = bars.size();
    }
    Reader host(split);
    const bool ready = host.add_session_correction(20310718, split.on_friday)
        && play(host, bars, "60", live ? first_day : 0);
    if (!ran(name, host, ready, bars.size())) return false;
    bool ok = true;
    for (std::size_t bar = 0; bar < bars.size(); ++bar) {
        if (host.looks[bar].flags.back() == '1') continue;
        std::cerr << "FAIL " << name << ": session.ismarket on the " << dates[bar / first_day] << ". at "
                  << split.opens / 60 + bar % first_day << ":00: expected 1, got 0\n";
        ok = false;
    }
    return ok;
}

// A daily bar can show the time of its close, on Friday 13:00. It has its day.
bool daily_bars() {
    Reader host(by_day);
    std::vector<Bar> bars;
    for (const int day : {17, friday, monday})
        bars.push_back(bar_at(at(day, day == friday ? early_close : closes), bars.size()));
    const bool ready = host.add_session_correction(20310718, by_day.on_friday);
    if (ready) host.run(bars.data(), static_cast<int>(bars.size()), "1D", "1D");
    if (!ran("daily bars", host, ready, bars.size())) return false;
    bool ok = true;
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const auto want = date_of(i == 0 ? 17 : i == 1 ? friday : monday);
        if (host.looks[i].date == want) continue;
        std::cerr << "FAIL daily bars: time_tradingday of bar " << i + 1 << ": expected " << want << ", got "
                  << host.looks[i].date << '\n';
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& market : {by_day, with_a_night}) {
        for (const bool live : {false, true}) ok &= check(market, true, live);
        // Nothing says that Friday ended: every bar has that day, and Monday changes it.
        ok &= check(market, false, false);
    }
    for (const bool live : {false, true}) ok &= bars_from_a_break(live);
    ok &= daily_bars();
    return ok ? 0 : 1;
}
