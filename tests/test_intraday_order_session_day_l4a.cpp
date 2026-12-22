#include "l4a_native_route_guard.hpp"
#include "oracle_fixture_config_shim.hpp"

// Covered TV controls exhaust six broker fills, then resume exactly at the
// declared trading-session day boundary (17:00 New York, with DST). Constant
// synthetic prices isolate the risk clock from strategy signals and PnL.
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace pineforge;
namespace {
int passed = 0, failed = 0;
#define CHECK(x) do { if (x) ++passed; else { ++failed; std::printf("FAIL %d %s\n", __LINE__, #x); } } while (0)
constexpr int64_t hour = 3600000;
constexpr int64_t minute = 60000;

class SessionOrders : public pineforge::source::PineStrategyHost {
public:
    bool market_close;
    explicit SessionOrders(const std::string& display_zone, bool close_command = false)
        : market_close(close_command) {
        initial_capital_ = 1000000;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1;
        adapter_.cap = 6;
        process_orders_on_close_ = true;
        commission_value_ = 0;
        slippage_ = 0;
        syminfo_mintick_ = 0.01;
        syminfo_.pointvalue = 1;
        set_syminfo_timezone("America/New_York");
        set_syminfo_session("1700-1700");
        set_chart_timezone(display_zone);
        set_syminfo_metadata("intraday_cap_count_pooc_full_close_fills", 1.0);
    }
    void on_source_bar(const Bar&) override {
        if (market_close && signed_position_size() > 0) strategy_close("L");
        const bool request = bar_index_ == 0 || bar_index_ == 2 || bar_index_ == 4
            || (bar_index_ >= 6 && bar_index_ <= 10)
            || bar_index_ == 12 || bar_index_ == 14 || bar_index_ == 16;
        if (request && signed_position_size() == 0) {
            strategy_entry("L", true);
            if (!market_close)
                strategy_exit("X", "L", 101.0, std::numeric_limits<double>::quiet_NaN());
        }
    }
    const TradeLedger& rows() const { return trades_; }
};

std::vector<Bar> session_bars(int64_t day, int reset_hour) {
    const int64_t offsets[] = {
        6*hour, 6*hour+15*minute, 8*hour, 8*hour+15*minute,
        10*hour, 10*hour+15*minute, 11*hour, 15*hour+45*minute,
        16*hour, reset_hour*hour-15*minute, reset_hour*hour,
        reset_hour*hour+15*minute, reset_hour*hour+30*minute,
        reset_hour*hour+45*minute, reset_hour*hour+60*minute,
        reset_hour*hour+75*minute, 24*hour, 24*hour+15*minute,
    };
    std::vector<Bar> bars;
    for (int64_t offset : offsets) bars.push_back({100, 101, 100, 100, 1, day+offset});
    return bars;
}

void test_session_boundary_uses_exchange_clock_and_dst() {
    struct Date { int64_t day; int reset_hour; };
    for (const Date date : {Date{1744243200000LL,21}, Date{1762128000000LL,22},
                            Date{1741305600000LL,22}, Date{1741564800000LL,21}}) {
        const auto bars = session_bars(date.day, date.reset_hour);
        for (const char* chart_zone : {"", "UTC", "Asia/Taipei", "America/New_York"}) {
          for (bool market_close : {false, true}) {
            SessionOrders engine(chart_zone, market_close);
            engine.run(bars.data(), static_cast<int>(bars.size()));
            CHECK(engine.rows().size() == 6);
            if (engine.rows().size() != 6) continue;
            CHECK(engine.rows()[0].entry_time == date.day+6*hour);
            CHECK(engine.rows()[1].entry_time == date.day+8*hour);
            CHECK(engine.rows()[2].entry_time == date.day+10*hour);
            CHECK(engine.rows()[3].entry_time == date.day+date.reset_hour*hour);
            CHECK(engine.rows()[4].entry_time == date.day+date.reset_hour*hour+30*minute);
            CHECK(engine.rows()[5].entry_time == date.day+date.reset_hour*hour+60*minute);
          }
        }
    }
}

Bar bar_at(int64_t time) {
    return {100, 100, 100, 100, 1, time};
}

class LegacyClock : public pineforge::source::PineStrategyHost {
public:
    LegacyClock() {
        source::PineStrategyConfig config;
        config.process_orders_on_close = true;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "paper:spindle");
        set_pine_risk_max_intraday_filled_orders(limit);
    }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            // Three buys and three sells spend six fills and leave no position.
            for (int i = 0; i < limit; ++i)
                strategy_order("fill" + std::to_string(i), i < limit / 2, 1);
        } else {
            strategy_order("reopen", true, 1);
        }
    }
    void exhaust_at(int64_t time) {
        first_ = bar_at(time);
    }
    bool latched_at(int64_t time) {
        // Replay the same six fills so asking once cannot spend another slot.
        const Bar bars[] = {first_, bar_at(time)};
        run(bars, 2, "1", "1");
        if (!last_error().empty() || script_bars_processed() != 2 || trade_count() != limit / 2) {
            std::fprintf(stderr, "FAIL NOT COMPARED: expected 2 bars and 3 round trips, got "
                         "%lld bars and %d round trips; %s\n",
                         static_cast<long long>(script_bars_processed()), trade_count(), last_error().c_str());
            std::exit(EXIT_FAILURE);
        }
        return live_position_size() == 0;
    }
private:
    static constexpr int limit = 6;
    Bar first_{};
};

// The daily indicator keeps Sunday's stamp on Monday. The broker gives
// the strategy a fresh fill budget at each session open.
void test_native_holiday_merge_does_not_hold_broker_limit() {
    constexpr int64_t sunday_open = 1748210400000LL;
    constexpr int64_t monday_open = sunday_open + 24*hour;
    constexpr int64_t tuesday_open = sunday_open + 48*hour;
    constexpr int64_t wednesday_open = sunday_open + 72*hour;
    NativeDayPartition partition;
    partition.tz = "America/Chicago";
    partition.session = "1700-1600";
    partition.stamps = {sunday_open, tuesday_open};
    partition.trade_day = {
        session_day_index(tuesday_open-hour, partition.tz, partition.session),
        session_day_index(wednesday_open-hour, partition.tz, partition.session),
    };
    partition.last_bound = wednesday_open-hour;
    NativeDayPartitionScope scope(&partition);
    const auto indicator_day = session_day_index(sunday_open, partition.tz, partition.session);
    CHECK(session_day_index(monday_open, partition.tz, partition.session) == indicator_day);
    const Bar daily[] = {bar_at(sunday_open), bar_at(tuesday_open)};
    for (const char* display_zone : {"UTC", "Asia/Taipei"}) {
        LegacyClock engine;
        engine.set_syminfo_timezone(partition.tz);
        engine.set_syminfo_session(partition.session);
        engine.set_chart_timezone(display_zone);
        if (!engine.set_native_security_feed("D", daily, 2)) {
            std::fprintf(stderr, "FAIL NOT COMPARED: expected two daily stamps, feed refused: %s\n",
                         engine.last_error().c_str());
            std::exit(EXIT_FAILURE);
        }
        engine.exhaust_at(sunday_open+hour);
        CHECK(engine.latched_at(monday_open-minute));
        CHECK(!engine.latched_at(monday_open));
        engine.exhaust_at(monday_open+hour);
        CHECK(engine.latched_at(tuesday_open-minute));
        CHECK(!engine.latched_at(tuesday_open));
    }
    CHECK(active_native_day_partition() == &partition);
    CHECK(session_day_index(monday_open, partition.tz, partition.session) == indicator_day);
}

void test_other_timed_sessions_resume_on_the_next_open() {
    struct Market {
        const char* timezone;
        const char* session;
        int64_t open;
        int64_t before_reopen;
    };
    constexpr int64_t day = 1748304000000LL;
    for (const Market market : {
            // expectation corrected: the day's last minute 09:29 -> 23:59, because a bar
            // ahead of the opening counts for its own date, as recorded on TradingView.
            Market{"America/New_York", "0930-1600", day+13*hour+30*minute, 9*hour+31*minute},
            Market{"America/Chicago", "1700-1600", day+22*hour, minute},
            // The daily stamp falls in the closed hour. Check the last
            // trading hour and the actual reopen.
            Market{"America/New_York", "1800-1700", day+22*hour, 2*hour}}) {
        LegacyClock engine;
        engine.set_syminfo_timezone(market.timezone);
        engine.set_syminfo_session(market.session);
        engine.set_chart_timezone("Asia/Taipei");
        engine.exhaust_at(market.open+hour);
        CHECK(engine.latched_at(market.open+24*hour-market.before_reopen));
        CHECK(!engine.latched_at(market.open+24*hour));
    }
}

void test_continuous_and_unconfigured_sessions_keep_exchange_clock() {
    for (const char* session : {"", "24x7", "0000-0000"}) {
        LegacyClock utc;
        utc.set_syminfo_session(session);
        CHECK(utc.set_syminfo_string("session_kind", "regular"));
        utc.exhaust_at(1744243200000LL+15*hour);
        CHECK(utc.latched_at(1744243200000LL+21*hour));
        CHECK(!utc.latched_at(1744243200000LL+24*hour));
        LegacyClock shifted;
        shifted.set_syminfo_session(session);
        CHECK(shifted.set_syminfo_string("session_kind", "regular"));
        shifted.set_chart_timezone("Asia/Taipei");
        shifted.exhaust_at(1744243200000LL+15*hour);
        CHECK(shifted.latched_at(1744243200000LL+15*hour+45*minute));
        // expectation corrected: unlatched -> latched, because midnight
        // on the chart still belongs to the same exchange day in UTC.
        CHECK(shifted.latched_at(1744243200000LL+16*hour));
        CHECK(!shifted.latched_at(1744243200000LL+24*hour));
    }
}
}

int main() {
    test_session_boundary_uses_exchange_clock_and_dst();
    test_native_holiday_merge_does_not_hold_broker_limit();
    test_other_timed_sessions_resume_on_the_next_open();
    test_continuous_and_unconfigured_sessions_keep_exchange_clock();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
