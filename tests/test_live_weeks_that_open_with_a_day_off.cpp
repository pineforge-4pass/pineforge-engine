#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// "Trading on any other date that is off belongs to the next trading date. So on a chart of weeks trading on a Friday
// off opens the next week's bar, and on a chart of months trading on a month's last day, if it is off, opens the next
// month's" (docs/pages/timeframes.md). The exchange's own bar of such a week or month is stamped there, in the week or
// the month before, or at the usual opening of its first own date. A run knows the day off by its date, or by the list
// of all trading days, which has one day for the two dates. Either way a live run takes this bar and those behind it,
// for "a confirmed bar is missing only where the session and the run's lists of days off, of short days and of all
// trading days have one" (docs/pages/streaming.md). So a week that is off has no bar, also where one of its dates
// trades for the week behind. The script has the bars and the trades of a run over history. Where a bar is really
// missing, the run still stops. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int year, int month, int day) { return native_calendar::native_civil_days(year, month, day); }
constexpr Stamp weekday(Stamp date) { return (date + 3) % 7; }  // Monday is 0

// Every weekday trades from a Monday to a Friday in winter, but for these.
constexpr Stamp first_date = on(2031, 11, 3), last_date = on(2032, 2, 27);
struct Off {
    Stamp first, last;
    Stamp trades = 0;  // the one of these dates that trades, for the next date that isn't off, or none
};
constexpr Off dates_off[]{{on(2031, 11, 28), on(2031, 11, 28), on(2031, 11, 28)},  // it ends a week and a month
                          {on(2031, 12, 8), on(2031, 12, 12)},                     // a week in which nothing trades
                          {on(2032, 1, 12), on(2032, 1, 16), on(2032, 1, 12)},     // a week with its Monday alone
                          {on(2032, 2, 9), on(2032, 2, 13), on(2032, 2, 13)}};     // and one with its Friday alone
constexpr const Off* off_at(Stamp date) {
    for (const Off& off : dates_off)
        if (off.first <= date && date <= off.last) return &off;
    return nullptr;
}

struct Market {
    const char *hours, *zone;
    int opens, closes;      // each trading day, in minutes from 0:00 UTC of its date
    bool on_friday = false; // a Monday opens on Friday's evening, else on Sunday's
};
constexpr Market markets[]{{"1800-1700", "America/New_York", -60, 1320},
                           {"1700-1600", "America/Chicago", -60, 1320},
                           {"1500-0500,0845-1345", "Asia/Taipei", -1020, 345, true}};

enum Told { TheDates, TheList, Both };
constexpr const char* told_names[]{"told the days off", "told all trading days", "told both"};

struct Scene {
    const Market& market;
    bool months;  // the rows and the chart, else weeks
    Told told;
    bool usual;   // each row has the usual opening of its first own date, else that of the trading in it

    std::string name() const {
        return std::string(market.hours) + ", " + (months ? "months" : "weeks") + ", " + told_names[told]
            + (usual ? ", stamped at the usual opening" : ", stamped with the day off");
    }
};

struct Data {
    std::vector<Bar> rows;
    SessionDates::Values days;
};
Data data_of(const Scene& scene) {
    Data data;
    const Market& market = scene.market;
    const auto opening = [&](Stamp date) {
        return ((market.on_friday && weekday(date) == 0 ? date - 2 : date) * 1440 + market.opens) * minute;
    };
    const auto price = [](std::size_t k) { return 1000.0 + static_cast<double>(k * 7919 % 997); };
    Stamp held = -1, early = 0;
    for (Stamp date = first_date; date <= last_date; ++date) {
        if (weekday(date) > 4) continue;
        if (const Off* const off = off_at(date)) {
            early = off->trades;
            continue;
        }
        const Stamp opens = opening(early ? early : date);
        early = 0;
        const auto k = data.days.size();
        const double open = price(k), close = price(k + 1);
        const Bar day{open, std::max(open, close) + 1, std::min(open, close) - 1, close, 1,
                      scene.usual ? opening(date) : opens};
        data.days.emplace_back(opens, (date * 1440 + market.closes) * minute);
        const Stamp period = scene.months ? native_calendar::native_civil_date(date).month : (date + 3) / 7;
        if (std::exchange(held, period) != period) {
            data.rows.push_back(day);
            continue;
        }
        Bar& row = data.rows.back();
        row.high = std::max(row.high, day.high);
        row.low = std::min(row.low, day.low);
        row.close = close;
        row.volume += 1;
    }
    return data;
}

class Script final : public source::PineStrategyHost {
public:
    std::vector<std::array<double, 6>> bars;

    bool tell(const Scene& scene, const SessionDates::Values& days) {
        set_syminfo_type("futures");
        set_syminfo_timezone(scene.market.zone);
        set_syminfo_session(scene.market.hours);
        bool ok = true;
        if (scene.told != TheList)
            for (const Off& off : dates_off)
                for (Stamp date = off.first; date <= off.last; ++date) {
                    const auto day = native_calendar::native_civil_date(date);
                    ok = add_session_holiday(static_cast<int>(day.year * 10000 + day.month * 100 + day.day)) && ok;
                }
        if (scene.told != TheDates) ok = set_symbol_calendar(days) && ok;
        return ok;
    }

private:
    void on_source_bar(const Bar& bar) override {
        bars.push_back({static_cast<double>(bar.timestamp),
                        static_cast<double>(pine_time_tradingday_calendar(bar.timestamp)), bar.open, bar.high, bar.low,
                        bar.close});
        // In and out on every bar.
        if (signed_position_size() > 0) strategy_close("A");
        else strategy_entry("A", true);
    }
};

// How many of the rows a live run takes. It has the first ones from the beginning: three weeks or a month.
std::size_t takes(Script& script, const Scene& scene, const Data& data) {
    std::size_t taken = scene.months ? 1 : 3;
    const char* const period = scene.months ? "1M" : "1W";
    if (!script.tell(scene, data.days)
        || !script.stream_begin(data.rows.data(), static_cast<int>(taken), period, period)) return 0;
    while (taken < data.rows.size() && script.stream_push_bar(data.rows[taken])) ++taken;
    return taken;
}

bool same_trades(const Script& one, const Script& other) {
    if (!one.trade_count() || one.trade_count() != other.trade_count()) return false;
    for (int i = 0; i < one.trade_count(); ++i) {
        const auto a = one.get_trade(i), b = other.get_trade(i);
        if (a.entry_time != b.entry_time || a.exit_time != b.exit_time || a.entry_price != b.entry_price
            || a.exit_price != b.exit_price || a.qty != b.qty) return false;
    }
    return true;
}

bool goes_on(const Scene& scene, const Data& data) {
    const char* const period = scene.months ? "1M" : "1W";
    Script whole, live;
    if (whole.tell(scene, data.days))
        whole.run(data.rows.data(), static_cast<int>(data.rows.size()), period, period);
    if (!whole.last_error().empty() || whole.bars.size() != data.rows.size()) {
        std::cerr << "NOT COMPARED " << scene.name() << ": expected " << data.rows.size()
                  << " bars over history, got " << whole.bars.size() << ", '" << whole.last_error() << "'\n";
        return false;
    }
    const auto taken = takes(live, scene, data);
    if (taken == data.rows.size() && live.bars == whole.bars && same_trades(live, whole)) return true;
    std::cerr << "FAIL " << scene.name() << ": expected all " << data.rows.size()
              << " rows and the bars and trades of the run over history, got " << taken << " rows, " << live.bars.size()
              << " bars" << (live.bars == whole.bars ? " alike" : "") << " and " << live.trade_count()
              << " trades, '" << live.last_error() << "'\n";
    return false;
}

// The run stops at this row, for a bar is missing in front of it.
bool stops(const Scene& scene, const Data& data, std::size_t row, const std::string& what) {
    Script live;
    const auto taken = takes(live, scene, data);
    if (taken == row && live.last_error().find("the first missing bar opens at") != std::string::npos) return true;
    std::cerr << "FAIL " << scene.name() << ", " << what << ": expected a stop at row " << row
              << " that names the missing bar, got " << taken << " of " << data.rows.size() << " rows, '"
              << live.last_error() << "'\n";
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const bool months : {false, true})
            for (const Told told : {TheDates, TheList, Both})
                for (const bool usual : {false, true}) {
                    const Scene scene{market, months, told, usual};
                    const Data data = data_of(scene);
                    ok &= goes_on(scene, data);
                    // The bars that open with a day off, and the one behind the week in which nothing trades.
                    const auto each = months ? std::vector<std::size_t>{1, 2} : std::vector<std::size_t>{4, 5, 9, 12};
                    for (const std::size_t missing : each) {
                        Data cut = data;
                        cut.rows.erase(cut.rows.begin() + static_cast<std::ptrdiff_t>(missing));
                        ok &= stops(scene, cut, missing, "without row " + std::to_string(missing));
                    }
                    if (months || told != TheList || !usual) continue;
                    // The last ten days begin with the Friday off. They don't say that nothing traded in front of it.
                    Data late = data;
                    late.rows.erase(late.rows.begin(), late.rows.begin() + 9);
                    late.days.erase(late.days.begin(), late.days.end() - 10);
                    ok &= stops(scene, late, 3, "with a list that begins in the last week off");
                }
    return ok ? 0 : 1;
}
