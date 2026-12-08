#include <pineforge/engine.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <vector>

namespace {
using namespace pineforge;
constexpr std::int64_t minute = 60'000, step = 15 * minute, day = 1440 * minute;
constexpr auto monday = native_calendar::native_civil_days(2030, 1, 14) * day;

struct Reading {
    std::int64_t open, close, date;
    bool first, last;
};

class Script final : public source::PineStrategyHost {
public:
    explicit Script(std::int64_t night) : night_(night) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("2300-0030,0100-0200:23456");
        set_syminfo_metadata("session_legs", 1.0);
    }

    void on_source_bar(const Bar& bar) override {
        if (bar.timestamp < night_ || bar.timestamp >= night_ + 6 * step) return;
        const auto date = pine_time_tradingday(bar.timestamp, syminfo_.session, syminfo_.timezone);
        night_bars.push_back({bar.timestamp, time_close(), date,
                              session_isfirstbar_regular_, session_islastbar_regular_});
        if (bar.timestamp == night_) strategy_entry("limit", true, 17, na<double>(), 1);
        if (bar.timestamp == night_ + 5 * step) strategy_close_all();
    }

    std::vector<Reading> night_bars;
private:
    std::int64_t night_;
};

bool check(const char* row, int weekday, int days_to_morning) {
    const auto date = monday + weekday * day;
    const auto night = date + 23 * 60 * minute;
    const auto trading_date = date + days_to_morning * day;
    const auto morning = trading_date + 60 * minute;
    std::vector<Bar> bars;
    const auto append = [&](std::int64_t from, int count) {
        for (int i = 0; i < count; ++i) {
            const auto at = from + i * minute;
            // Only this minute in the third night bar crosses the resting buy.
            const double low = at == night + 34 * minute ? 16 : 19;
            bars.push_back({20, 21, low, 20, 1, at});
        }
    };
    append(date + 60 * minute, 60);
    append(night, 90);
    append(morning, 60);
    Script script(night);
    script.run(bars.data(), static_cast<int>(bars.size()), "1", "15", true, 4,
               MagnifierDistribution::ENDPOINTS);
    if (script.last_run_status() || !script.last_error().empty() || script.night_bars.size() != 6) {
        std::printf("%s NOT COMPARED: status=%d error='%s' night bars=%zu; want 0, '', 6\n",
                    row, script.last_run_status(), script.last_error().c_str(),
                    script.night_bars.size());
        return false;
    }
    bool ok = true;
    for (int i = 0; i < 6; ++i) {
        const auto& bar = script.night_bars[i];
        const auto open = night + i * step;
        if (bar.open != open) {
            std::printf("%s NOT COMPARED: night bar %d opens at %lld; want %lld\n",
                        row, i, (long long)bar.open, (long long)open);
            return false;
        }
        const bool matches = bar.close == open + step && bar.date == trading_date
            && bar.first == (i == 0) && bar.last == (i == 5);
        std::printf("%s %s bar %d: close/date/first/last %lld/%lld/%d/%d; "
                    "want %lld/%lld/%d/%d\n", row, matches ? "PASS" : "FAIL", i,
                    (long long)bar.close, (long long)bar.date, bar.first, bar.last,
                    (long long)(open + step), (long long)trading_date, i == 0, i == 5);
        ok &= matches;
    }
    std::printf("%s %s closed trades %zu; want 1\n", row,
                script.closed_trade_count() == 1 ? "PASS" : "FAIL", script.closed_trade_count());
    if (script.closed_trade_count() != 1) {
        std::printf("%s fill bar NOT COMPARED: need one closed trade, got %zu\n",
                    row, script.closed_trade_count());
        return false;
    }
    // Four morning bars, then two night bars before the crossing.
    const auto trade = script.get_trade(0);
    std::printf("%s %s fill bar %d; want 6\n", row,
                trade.entry_bar_index == 6 ? "PASS" : "FAIL", trade.entry_bar_index);
    return trade.entry_bar_index == 6 && ok;
}
}  // namespace

int main() {
    const bool midweek = check("midweek", 2, 1);
    const bool weekend = check("before weekend", 4, 3);
    return midweek && weekend ? 0 : 1;
}
