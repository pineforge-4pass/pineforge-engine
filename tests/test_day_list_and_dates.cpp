#include <pineforge/native_calendar.hpp>
#include <pineforge/native_host.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

// A run learns its trading days from a list of openings and closings, or from the usual
// hours and the dates that differ: a day off, one that opens late, one that closes early.
// Here both name the same days. So every requested bar is the same, for a script with the
// list, a script with the dates and a program with the dates.
//
// docs/pages/timeframes.md and docs/pages/mtf.md say which bars these are. A date with
// hours of its own trades in exactly these hours. Bars within a day begin anew at the
// day's first bar, and the short last one ends with the day. A week opens with its first
// trading day and is complete on the bar that reaches the end of its last one. Hours,
// dates and prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
constexpr Stamp hour = 3'600'000;

// An hour of 2030, in January by the clock of UTC and in March by that of New York, which
// goes forward on Sunday the 10th.
constexpr Stamp at(int month, int date, int clock) {
    const int behind = month == 1 ? 0 : date < 10 ? 5 : 4;
    return (native_calendar::native_civil_days(2030, month, date) * 24 + clock + behind) * hour;
}
constexpr Stamp january(int date, int clock) { return at(1, date, clock); }
constexpr Stamp march(int date, int clock) { return at(3, date, clock); }

struct Day {
    int date, opens, closes;
};

// A requested bar: the first and the last bar of the chart in it, and its opening.
struct Part {
    double first, last;
    Stamp opened;
};

constexpr std::array<const char*, 2> periods{"240", "W"};

// It trades from Monday to Friday, 08:00 to 16:00, except on the dates named here.
constexpr char usual[] = "0800-1600:23456";

struct Market {
    const char* zone;
    int month, from, to;   // the month, the first and the last date of the chart
    std::vector<int> off;
    std::vector<Day> own;  // the dates with hours of their own
    std::array<std::vector<Part>, periods.size()> parts;
};

const std::array<Market, 2> markets{{
    // The 23rd opens late and the 25th closes early.
    {"UTC", 1, 14, 28, {21}, {{23, 10, 16}, {25, 8, 11}},
     {{{{1, 4, january(14, 8)}, {5, 8, january(14, 12)}, {9, 12, january(15, 8)}, {13, 16, january(15, 12)},
        {17, 20, january(16, 8)}, {21, 24, january(16, 12)}, {25, 28, january(17, 8)}, {29, 32, january(17, 12)},
        {33, 36, january(18, 8)}, {37, 40, january(18, 12)}, {41, 44, january(22, 8)}, {45, 48, january(22, 12)},
        {49, 52, january(23, 10)}, {53, 54, january(23, 14)}, {55, 58, january(24, 8)}, {59, 62, january(24, 12)},
        {63, 65, january(25, 8)}, {66, 69, january(28, 8)}, {70, 73, january(28, 12)}},
       {{1, 40, january(14, 8)}, {41, 65, january(22, 8)}}}}},
    // The first day after the clocks have gone forward opens late. The 13th holds a single
    // short bar of 240 minutes. Counted from the usual opening it would be two.
    {"America/New_York", 3, 4, 15, {}, {{11, 10, 16}, {13, 11, 14}},
     {{{{1, 4, march(4, 8)}, {5, 8, march(4, 12)}, {9, 12, march(5, 8)}, {13, 16, march(5, 12)},
        {17, 20, march(6, 8)}, {21, 24, march(6, 12)}, {25, 28, march(7, 8)}, {29, 32, march(7, 12)},
        {33, 36, march(8, 8)}, {37, 40, march(8, 12)}, {41, 44, march(11, 10)}, {45, 46, march(11, 14)},
        {47, 50, march(12, 8)}, {51, 54, march(12, 12)}, {55, 57, march(13, 11)}, {58, 61, march(14, 8)},
        {62, 65, march(14, 12)}, {66, 69, march(15, 8)}, {70, 73, march(15, 12)}},
       {{1, 40, march(4, 8)}, {41, 73, march(11, 10)}}}}},
}};

std::vector<Day> trading_days(const Market& market) {
    std::vector<Day> days;
    for (int date = 1; date <= 31; ++date) {
        const auto weekday = (native_calendar::native_civil_days(2030, market.month, date) + 4) % 7;  // Sunday is 0
        if (weekday == 0 || weekday == 6) continue;
        if (std::find(market.off.begin(), market.off.end(), date) != market.off.end()) continue;
        const auto own = std::find_if(market.own.begin(), market.own.end(),
                                      [date](const Day& day) { return day.date == date; });
        days.push_back(own != market.own.end() ? *own : Day{date, 8, 16});
    }
    return days;
}

// A chart of 60 minutes. The price of a bar is its number.
std::vector<Bar> chart_bars(const Market& market) {
    std::vector<Bar> bars;
    for (const auto& day : trading_days(market)) {
        if (day.date < market.from || day.date > market.to) continue;
        for (int clock = day.opens; clock < day.closes; ++clock) {
            const double price = static_cast<double>(bars.size() + 1);
            bars.push_back({price, price, price, price, 1, at(market.month, day.date, clock)});
        }
    }
    return bars;
}

std::int32_t key(const Market& market, int date) { return 20300000 + market.month * 100 + date; }

std::string hours(const Day& day) {
    const auto two = [](int clock) { return (clock < 10 ? "0" : "") + std::to_string(clock) + "00"; };
    return two(day.opens) + "-" + two(day.closes);
}

// The last complete bar of each period as one bar of the chart reads it.
using Row = std::array<Bar, periods.size()>;

class Script final : public source::PineStrategyHost {
public:
    std::vector<Row> rows;

private:
    Row now_{};

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        int site = 0;
        for (const char* period : periods) register_security_eval(site++, period, input_tf_, false, false);
    }
    void evaluate_security(int site, const Bar& bar, bool complete) override {
        if (complete) now_.at(static_cast<std::size_t>(site)) = bar;
    }
    void on_source_bar(const Bar&) override { rows.push_back(now_); }
};

class Program final : public NativeStrategyHost {
public:
    std::vector<Row> rows;

private:
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        Row now{};
        for (std::size_t i = 0; i < now.size(); ++i)
            if (const auto bar = native_series_bar(i)) now[i] = *bar;
        rows.push_back(now);
    }
};

auto values(const Bar& bar) {
    return std::make_tuple(bar.timestamp, bar.open, bar.high, bar.low, bar.close, bar.volume);
}

std::string words(const Bar& bar, int month) {
    if (values(bar) == values(Bar{})) return "none";
    const Stamp opened = bar.timestamp / hour - native_calendar::native_civil_days(2030, month, 1) * 24;
    return "bars " + std::to_string(static_cast<int>(bar.open)) + " to " + std::to_string(static_cast<int>(bar.close))
        + " (low " + std::to_string(static_cast<int>(bar.low)) + ", high " + std::to_string(static_cast<int>(bar.high))
        + ", volume " + std::to_string(static_cast<int>(bar.volume)) + "), opened on day "
        + std::to_string(opened / 24 + 1) + " at " + std::to_string(opened % 24) + ":00 UTC";
}

// `told`: the run has taken its days.
template <class Host>
bool check(Host& host, const char* who, const char* kind, const Market& market, bool told) {
    const auto chart = chart_bars(market);
    if (told) host.run(chart.data(), static_cast<int>(chart.size()), "60", "60");
    if (!told || host.last_run_status() != 0 || !host.last_error().empty() || host.rows.size() != chart.size()) {
        std::cerr << "NOT COMPARED " << who << " [" << kind << ", " << market.zone << "]: expected " << chart.size()
                  << " bars and no error, got " << (told ? "" : "a refusal, ") << host.rows.size() << " bars and '"
                  << host.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < periods.size(); ++i) {
        for (std::size_t bar = 1; bar <= chart.size(); ++bar) {
            Bar want{};
            for (const auto& part : market.parts[i])
                if (part.last <= static_cast<double>(bar))
                    want = {part.first, part.last, part.first, part.last, part.last - part.first + 1, part.opened};
            const Bar& got = host.rows[bar - 1][i];
            if (values(want) == values(got)) continue;
            std::cerr << "FAIL " << who << " [" << kind << ", " << market.zone << "]: " << periods[i] << " on bar "
                      << bar << ": expected " << words(want, market.month) << "; got " << words(got, market.month)
                      << '\n';
            ok = false;
        }
    }
    return ok;
}

bool script(const Market& market, const char* kind, bool listed) {
    Script host;
    host.set_syminfo_timezone(market.zone);
    host.set_syminfo_session(usual);
    host.set_syminfo_type(kind);
    if (listed) {
        std::vector<std::pair<Stamp, Stamp>> days;
        for (const auto& day : trading_days(market))
            days.emplace_back(at(market.month, day.date, day.opens), at(market.month, day.date, day.closes));
        return check(host, "a script with the list", kind, market, host.set_symbol_calendar(days));
    }
    bool told = true;
    for (const int date : market.off) told &= host.add_session_holiday(key(market, date));
    for (const auto& day : market.own) told &= host.add_session_correction(key(market, day.date), hours(day).c_str());
    return check(host, "a script with the dates", kind, market, told);
}

bool program(const Market& market, const char* kind) {
    NativeRunSpec spec;
    spec.identity = {"day-list-and-dates", 1};
    spec.input_tf = spec.script_tf = "60";
    spec.ticker = "MADE";
    spec.tickerid = "TEST:MADE";
    spec.type = kind;
    spec.currency = spec.basecurrency = "USD";
    spec.timezone = market.zone;
    spec.session = usual;
    for (const int date : market.off) spec.session_holidays.push_back(key(market, date));
    for (const auto& day : market.own) spec.session_corrections.emplace_back(key(market, day.date), hours(day));
    spec.initial_capital = 10'000;
    spec.point_value = spec.account_fx = 1;
    spec.price_tick = 0.01;
    spec.fee_kind = NativeFeeKind::Percent;
    spec.fee_value = 0;
    // As the requests of a script: on the grid of the chart, and only the calendar ends a day.
    spec.series_on_chart_grid = spec.series_wait_for_close = true;
    for (const char* period : periods) spec.subscriptions.emplace_back().tf = period;
    Program host;
    return check(host, "a program with the dates", kind, market,
                 host.configure_native(spec).status == NativeSetupStatus::Applied);
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& market : markets)
        for (const char* kind : {"stock", "crypto"}) {
            ok &= script(market, kind, true);
            ok &= script(market, kind, false);
            ok &= program(market, kind);
        }
    return ok ? 0 : 1;
}
