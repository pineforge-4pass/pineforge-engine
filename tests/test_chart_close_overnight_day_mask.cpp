#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <vector>

namespace {
using namespace pineforge;
constexpr std::int64_t minute = 60'000;
constexpr std::int64_t day = 24 * 60 * minute;
constexpr std::int64_t monday = 1704067200000LL;  // 2024-01-01 00:00 UTC

class Clock final : public source::PineStrategyHost {
public:
    Clock(std::int64_t cutoff, const char* session, const char* zone)
        : cutoff_(cutoff), session_(session), zone_(zone) {
        source::PineStrategyConfig cfg;
        cfg.process_orders_on_close = true;
        configure_pine_strategy(cfg);
        set_syminfo_timezone(zone);
        set_syminfo_session(session);
    }

    void on_source_bar(const Bar& bar) override {
        opens.push_back(bar.timestamp);
        const auto close = time_close();
        closes.push_back(close);
        session_closes.push_back(pine_time_close(bar.timestamp, "15", session_, zone_, "15"));
        if (pine_bar_index() == 0) strategy_entry("unit", true);
        else if (!is_na(close) && close >= cutoff_) strategy_close_all();
    }
    std::vector<std::int64_t> opens, closes, session_closes;
private:
    const std::int64_t cutoff_;
    const char* session_;
    const char* zone_;
};

int check(const char* name, int weekday, bool session_day_listed,
          const char* session = "1800-0235,0930-1200:23456", const char* zone = "UTC",
          int offset = 0, int night_hour = 18) {
    const auto midnight = monday + weekday * day - offset * 60 * minute;
    const auto morning = midnight + 10 * 60 * minute;
    const auto night = midnight + night_hour * 60 * minute;
    const Bar bars[] = {{32, 33, 31, 32, 10, morning},
                        {32, 34, 31, 33, 10, night},
                        {32, 36, 31, 35, 10, night + 15 * minute}};
    Clock host(night + 30 * minute, session, zone);
    host.run(bars, 3, "15", "15", false);
    if (host.last_run_status() != 0 || !host.last_error().empty() || host.opens.size() != 3) {
        std::printf("NOT COMPARED %s: status %d (want 0), error '%s' (want empty), "
                    "bars %zu (want 3)\n", name, host.last_run_status(),
                    host.last_error().c_str(), host.opens.size());
        return 2;
    }
    for (int i = 0; i < 3; ++i) {
        if (host.opens[i] != bars[i].timestamp) {
            std::printf("NOT COMPARED %s: open %lld (want %lld)\n", name,
                        static_cast<long long>(host.opens[i]), static_cast<long long>(bars[i].timestamp));
            return 2;
        }
        const auto want = bars[i].timestamp + 15 * minute;
        const auto want_session = (i == 0 || session_day_listed) ? want : na<std::int64_t>();
        if (host.closes[i] != want || host.session_closes[i] != want_session) {
            std::printf("FAIL %s bar %d: chart close %lld (want %lld), "
                        "explicit session close %lld (want %lld)\n", name, i,
                        static_cast<long long>(host.closes[i]), static_cast<long long>(want),
                        static_cast<long long>(host.session_closes[i]), static_cast<long long>(want_session));
            return 1;
        }
    }
    if (host.closed_trade_count() != 1) {
        std::printf("NOT COMPARED %s: closed trades %zu (want 1)\n", name, host.closed_trade_count());
        return 2;
    }
    const auto trade = host.get_trade(0);
    const bool ok = trade.entry_bar_index == 0 && trade.entry_price == 32
        && trade.exit_bar_index == 2 && trade.exit_price == 35 && !trade.open_at_end;
    std::printf("%s %s day %d: bar %d @ %g -> bar %d @ %g (want bar 0 @ 32 -> bar 2 @ 35)\n",
                ok ? "PASS" : "FAIL", name, weekday, trade.entry_bar_index, trade.entry_price,
                trade.exit_bar_index, trade.exit_price);
    return ok ? 0 : 1;
}

bool check_close(const char* text, std::int64_t at, std::int64_t symbol, std::int64_t argument) {
    const auto chart = detail::symbol_session_time_close(at, "15", text, "UTC", "15");
    const auto explicit_close = pine_time_close(at, "15", text, "UTC", "15");
    if (chart == symbol && explicit_close == argument) return true;
    std::printf("FAIL %s at %lld: symbol/argument %lld/%lld (want %lld/%lld)\n", text,
                (long long)at, (long long)chart, (long long)explicit_close,
                (long long)symbol, (long long)argument);
    return false;
}
}  // namespace

int main() {
    // Monday through Thursday: both evening bars have a close; only the
    // second reaches the cutoff, so bar 2 sells at its close of 35.
    for (int d = 0; d < 4; ++d)
        if (int rc = check("listed next day", d, true)) return rc;
    // Friday: the symbol window opened on a weekday. An explicit session
    // argument still excludes Saturday. The chart reaches the same cutoff.
    if (int rc = check("unlisted next day", 4, false)) return rc;
    for (int d : {3, 4}) {
        // The two local opens 15:00 and 15:15 close at 15:15 and 15:30.
        if (int rc = check("afternoon open", d, d == 3, "1500-0500,0845-1345:23456",
                           "Asia/Taipei", 8, 15)) return rc;
    }
    const auto friday = monday + 4 * day + 18 * 60 * minute;
    const auto sunday = friday + 2 * day;
    const auto missing = na<std::int64_t>();
    // A Sunday opening is masked on the symbol, even though its Monday end
    // is listed for the explicit argument. A single window tests its end day.
    if (!check_close("1800-0235,0930-1200:23456", sunday, missing, sunday + 15 * minute) ||
        !check_close("1800-0235:23456", friday, missing, missing) ||
        // Derived, not measured: Friday's piece files under Monday, derived by the trading-day rule (ii).
        !check_close("1800-0235,0930-1200", friday, friday + 15 * minute, missing)) return 1;
    return 0;
}
