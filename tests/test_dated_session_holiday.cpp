#include <pineforge/pineforge.h>
#include <pineforge/session_time.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <limits>
#include <vector>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
constexpr Stamp hour = 3'600'000;
constexpr Stamp day = 24 * hour;
constexpr Stamp wed = 1'893'542'400'000;  // 2030-01-02 UTC
constexpr Stamp thu = wed + day, fri = thu + day, start = 9 * hour + hour / 2;

struct Reader final : source::PineStrategyHost {
    struct Row {
        Stamp at, open, close, trading_date;
        bool change, first, last;
    };
    std::vector<Row> rows;

    void on_source_bar(const Bar& bar) override {
        const auto at = bar.timestamp;
        const auto& tz = syminfo_.timezone;
        const auto& hours = syminfo_.session;
        const bool change = !rows.empty() && tf_change(rows.back().at, at, "D", tz, hours);
        rows.push_back({at, pine_time(at, "D", "", "", session_timeframe(), tz, hours),
                        pine_time_close(at, "D", "", "", session_timeframe(), tz, hours),
                        pine_time_tradingday_calendar(at), change, session_isfirstbar_, session_islastbar_});
        if (rows.size() == 1) {
            const auto unset = std::numeric_limits<double>::quiet_NaN();
            strategy_entry("held", true, unset, unset, 1);
        } else if (at >= thu && session_islastbar_) {
            strategy_close_all("session end", true);
        }
    }
};

bool check(const char* name, int correction) {
    Reader reader;
    reader.set_syminfo_timezone("UTC");
    reader.set_syminfo_session("0930-1600:23456");
    auto* handle = static_cast<BacktestEngine*>(&reader);
    const int holiday = strategy_add_syminfo_session_holiday(handle, 20300103);
    const int hours = correction ? strategy_add_syminfo_session_correction(
        handle, correction, "0930-1300") : 0;
    if (holiday || hours) {
        std::cerr << name << " NOT COMPARED: expected setter results 0/0, got "
                  << holiday << '/' << hours << '\n';
        return false;
    }
    const bool own = correction == 20300103;
    const Stamp friday_end = fri + (correction == 20300104 ? 13 : 16) * hour;
    std::vector<Bar> bars;
    for (Stamp at : {wed + start, wed + 15 * hour + hour / 2, thu + start,
                     thu + 12 * hour + hour / 2, fri + start, friday_end - hour / 2}) {
        const double price = 21 + static_cast<double>(bars.size());
        bars.push_back({price, price, price, price, 1, at});
    }
    reader.run(bars.data(), static_cast<int>(bars.size()), "30", "30");
    if (reader.last_run_status() || !reader.last_error().empty() || reader.rows.size() != bars.size()) {
        std::cerr << name << " NOT COMPARED: expected status 0, no error, 6 bars; got "
                  << reader.last_run_status() << ", '" << reader.last_error() << "', "
                  << reader.rows.size() << " bars\n";
        return false;
    }
    for (std::size_t i = 0; i < bars.size(); ++i) {
        if (reader.rows[i].at != bars[i].timestamp) {
            std::cerr << name << " NOT COMPARED: expected bar " << bars[i].timestamp
                      << ", got " << reader.rows[i].at << '\n';
            return false;
        }
    }

    // Recorded on TradingView: a holiday's hours belong to the next trading day, and that day opens
    // with its first piece that has bars; made-up dates and prices
    const Stamp opens[] = {wed, thu, own ? fri : thu};
    const Stamp dates[] = {wed, own ? thu : fri, fri};
    const Stamp closes[] = {wed + 16 * hour, own ? thu + 13 * hour : friday_end, friday_end};
    // Rule: each piece has its own first and last bar, so the close fires at the end of Thursday's piece
    const int exit_bar = 3;
    bool failed = false;
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const auto& row = reader.rows[i];
        const Stamp date = dates[i / 2], close = closes[i / 2];
        const bool change = i == 2 || (own && i == 4);
        const bool first = i % 2 == 0;
        const bool last = i % 2 == 1;
        if (row.open != opens[i / 2] + start || row.close != close || row.trading_date != date
            || row.change != change || row.first != first || row.last != last) {
            std::cerr << name << " FAIL at " << row.at << ": expected open/close/date/change/first/last "
                      << opens[i / 2] + start << '/' << close << '/' << date << '/' << change << '/'
                      << first << '/' << last << ", got " << row.open << '/' << row.close << '/'
                      << row.trading_date << '/' << row.change << '/' << row.first << '/' << row.last << '\n';
            failed = true;
        }
    }
    if (reader.trade_count() != 1) {
        std::cerr << name << " FAIL: expected one closed trade, got " << reader.trade_count() << '\n';
        return false;
    }
    const auto trade = reader.get_trade(0);
    if (trade.entry_bar_index != 1 || trade.exit_bar_index != exit_bar) {
        std::cerr << name << " FAIL: expected entry/exit bars 1/" << exit_bar << ", got "
                  << trade.entry_bar_index << '/' << trade.exit_bar_index << '\n';
        failed = true;
    }
    return !failed;
}
}  // namespace

int main() {
    const bool regular = check("holiday", 0);
    const bool shortened = check("short Friday", 20300104);
    const bool overlap = check("Thursday in both lists", 20300103);
    return regular && shortened && overlap ? 0 : 1;
}
