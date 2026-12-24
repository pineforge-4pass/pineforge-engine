#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <vector>

// Behind the last row of a chart within the day each step ahead of time() is the next bar of the market's
// hours. A night apart from its day "opens on the trading date before its own [...] A Saturday with hours of
// its own is one of these dates: Monday opens on its evening" (docs/pages/timeframes.md). So behind the
// Saturday's day part comes a night, and behind that one Monday's day part. Where the run lists the Monday as
// off, only a bar can show that this night trades. Without one Tuesday opens "on the evening right before its
// own date" (the same page), and that is the one night between the Saturday and Tuesday. A live run takes the
// bars of the Saturday's evening all the same. The dates, hours and prices are made up. Commit 75761b9a went
// from the Saturday's last bar to the next day part and left the night out.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int hour = 60;
// Dates of July 2031 as day numbers. The 18th is a Friday, the 19th the Saturday with hours of its own.
constexpr Stamp on(int day) { return native_calendar::native_civil_days(2031, 7, day); }

struct Market {
    const char *hours, *saturday;
    int night_opens, night_closes;  // in minutes from midnight of the date on whose evening it begins
    int opens, closes;              // the day part
};
constexpr Market markets[]{
    {"1500-0500,0845-1345", "1500-0500,0845-1345", 900, 1740, 525, 825},
    {"1700-0100,0900-1500:23456", "1700-0100,0900-1500", 1020, 1500, 540, 900},
};

// The bars of an hour from Tuesday, the 15th, up to the first date behind the weekend. A Monday off trades nothing:
// the night behind it lies on its own evening, or on the Saturday's where the market trades that one (`shown`).
std::vector<Stamp> bars_of(const Market& market, bool monday_off, bool shown) {
    std::vector<Stamp> bars;
    const auto trade = [&](int day, int opens, int closes) {
        for (int at = opens; at < closes; at += hour) bars.push_back((on(day) * 1440 + at) * minute);
    };
    int before = 14;
    for (const int day : {15, 16, 17, 18, 19, monday_off ? 22 : 21}) {
        trade(day == 22 && !shown ? 21 : before, market.night_opens, market.night_closes);
        trade(day, market.opens, market.closes);
        before = day;
    }
    return bars;
}

class Reader final : public source::PineStrategyHost {
public:
    std::vector<Stamp> ahead;  // the bars behind the last row
    std::size_t seen = 0;      // the chart bars of the run

    Reader(const Market& market, Stamp last, std::size_t steps) : last_(last), steps_(static_cast<int>(steps)) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(market.hours);
    }

private:
    void on_source_bar(const Bar& bar) override {
        ++seen;
        if (bar.timestamp != last_) return;
        for (int step = 1; step <= steps_; ++step)
            ahead.push_back(pine_time_offset(bar.timestamp, -step, "", "", "", 0, false));
    }

    Stamp last_;
    int steps_;
};

bool check(const Market& market, int last_day, bool monday_off) {
    // expectation corrected: the Saturday's evening -> the Monday's, because no row shows the night in front of the
    // day off, as recorded on TradingView.
    const auto bars = bars_of(market, monday_off, false);
    std::vector<Bar> rows;
    for (const auto at : bars)
        if (at < (on(last_day) * 1440 + market.closes) * minute) rows.push_back({100, 100, 100, 100, 1, at});
    Reader host(market, rows.back().timestamp, bars.size() - rows.size());
    bool told = host.add_session_correction(20310719, market.saturday);
    if (monday_off) told = host.add_session_holiday(20310721) && told;
    if (told) host.run(rows.data(), static_cast<int>(rows.size()), "60", "60");
    const auto say = [&](const char* what) -> std::ostream& {
        return std::cerr << what << " [" << market.hours << "], rows up to the " << last_day << "th, the Monday "
                         << (monday_off ? "off: " : "a trading day: ");
    };
    const auto due = bars.size() - rows.size();
    if (!told || host.last_run_status() || !host.last_error().empty() || host.ahead.size() != due) {
        say("NOT COMPARED") << "expected " << due << " bars ahead without an error, got " << host.ahead.size()
                            << " and '" << host.last_error() << "'\n";
        return false;
    }
    for (std::size_t i = 0; i < due; ++i) {
        const auto want = bars[rows.size() + i];
        if (host.ahead[i] == want) continue;
        say("FAIL") << "bar " << i + 1 << " behind the last row expected at " << want << ", got " << host.ahead[i]
                    << '\n';
        return false;
    }
    return true;
}

// A live run on a chart of two hours takes the bars one by one from Friday's close on, with those of the
// Saturday's evening. The feed tells the time where no bar has come. Each part of a date begins with a chart bar
// of its own.
bool check_live(const Market& market, bool monday_off) {
    const auto bars = bars_of(market, monday_off, true);
    std::vector<Bar> rows;
    std::size_t history = 0, due = 0, in_part = 0;
    for (std::size_t i = 0; i < bars.size(); ++i) {
        rows.push_back({100, 100, 100, 100, 1, bars[i]});
        if (bars[i] < (on(18) * 1440 + market.closes) * minute) ++history;
        in_part = i && bars[i] - bars[i - 1] == hour * minute ? in_part + 1 : 0;
        due += in_part % 2 == 0;
    }
    Reader host(market, 0, 0);
    bool taken = host.add_session_correction(20310719, market.saturday);
    if (monday_off) taken = host.add_session_holiday(20310721) && taken;
    taken = taken && host.stream_begin(rows.data(), static_cast<int>(history), "60", "120");
    for (auto next = history; taken && next < rows.size(); ++next) {
        if (bars[next] - bars[next - 1] > hour * minute) taken = host.stream_advance_time(bars[next]);
        taken = taken && host.stream_push_bar(rows[next]);
    }
    taken = taken && host.stream_end(false);
    if (taken && host.last_error().empty() && host.seen == due) return true;
    std::cerr << "FAIL [" << market.hours << "] live, the Monday " << (monday_off ? "off" : "a trading day")
              << ": expected " << due << " chart bars without an error, got " << host.seen << " and '"
              << host.last_error() << "'\n";
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& market : markets)
        for (const bool monday_off : {false, true}) {
            for (const int last_day : {18, 19}) ok &= check(market, last_day, monday_off);
            ok &= check_live(market, monday_off);
        }
    return ok ? 0 : 1;
}
