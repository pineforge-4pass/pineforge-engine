#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// When the day of strategy.risk's daily limits ends, on a market whose night
// opens on the trading date before its own. Over a weekend that is Friday.
// The rule was measured on TradingView. The hours and prices are made up.
// The day begins with every bar on which session.isfirstbar is true, and on a
// date that the hours leave out with each session by the clock.

namespace {
using namespace pineforge;

// Night 18:30-03:15 and day 10:15-14:30. Monday's night opens on Friday.
constexpr char joined[] = "1830F-0315U1015-1430:3456|1830F3-0315F2U1015-1430:2";
constexpr char apart[] = "1830F-0315,1015-1430:3456|1830F3-0315F2,1015-1430:2";
constexpr char by_day[] = "1015-1430:23456";
// Evening trade from Monday to Thursday only, each for the date after it.
constexpr char evenings[] = "1015-1430:2|1830F-2130FU1015-1430:3456";
// One window from the evening before, and the same with a Monday that opens on
// Friday evening and pauses until its morning.
constexpr char through_the_night[] = "1830-1700:23456";
constexpr char long_monday[] = "1830-1700:3456|1830F3-0315F2,1015-1700:2";

// Minutes from Friday's midnight on the exchange clock.
constexpr int morning = 10 * 60 + 15, last_by_day = 14 * 60 + 15, night = 18 * 60 + 30;
constexpr int before_midnight = 23 * 60 + 45;
constexpr int saturday = 24 * 60, last_by_night = saturday + 3 * 60;
constexpr int thursday_before = -saturday, sunday = 2 * saturday;
constexpr int monday = 3 * saturday, tuesday = 4 * saturday;
constexpr int wednesday = 5 * saturday, thursday = 6 * saturday;

// A date that is off, or one with hours of its own.
struct Special {
    std::int32_t date;
    const char* hours = nullptr;
};
constexpr std::int32_t friday12 = 20010112, monday15 = 20010115, tuesday16 = 20010116;
constexpr std::int32_t wednesday17 = 20010117;

struct Hours {
    const char* usual;
    std::vector<Special> dates;
    Hours(const char* text, std::vector<Special> special = {}) : usual(text), dates(std::move(special)) {}
};

enum Action { Wait, Buy, Sell };
enum Limit { DailyLoss, FilledOrders };
struct RoundTrip {
    int entry, exit;
    double pnl;
    bool by_limit;
};

class Chart final : public source::PineStrategyHost {
public:
    explicit Chart(const Hours& hours) {
        source::PineStrategyConfig cfg{};
        cfg.initial_capital = 10000;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1;
        cfg.commission_value = 0;
        cfg.slippage = 0;
        cfg.process_orders_on_close = false;
        configure_pine_strategy(cfg);
        set_syminfo_timezone("Asia/Hong_Kong");
        set_syminfo_session(hours.usual);
        for (const auto& special : hours.dates)
            dates_taken_ &= special.hours ? add_session_correction(special.date, special.hours)
                                          : add_session_holiday(special.date);
    }

    void add(int minute, double price, Action call = Wait) {
        constexpr std::int64_t friday = 979'228'800'000LL;  // 2001-01-12 00:00 in Hong Kong
        bars_.push_back({price, price, price, price, 10, friday + minute * 60'000LL});
        calls_.push_back(call);
    }

    // Each call fills at the open of the next bar.
    void trip(int start, double sale) {
        add(start, 100, Buy);
        add(start + 15, 100, Sell);
        add(start + 30, sale);
    }

    // A trip that loses 90 - 100 = -10, then a lot held at its entry price.
    void lose_and_hold(int start) {
        add(start, 100, Buy);
        add(start + 15, 100, Sell);
        add(start + 30, 90, Buy);
        add(start + 45, 90);
    }

    bool trades(const std::string& row, const std::vector<RoundTrip>& expected) {
        run(bars_.data(), static_cast<int>(bars_.size()), "15", "15");
        if (!dates_taken_ || last_run_status() || !last_error().empty() || seen_ != bars_.size()) {
            std::cerr << "NOT COMPARED " << row << ": expected every date taken, status 0, no error, "
                      << bars_.size() << " bars; got " << (dates_taken_ ? "every" : "not every")
                      << " date, " << last_run_status() << ", '" << last_error() << "', "
                      << seen_ << " bars\n";
            return false;
        }
        bool ok = closed_trade_count() == expected.size() && live_position_size() == 0;
        for (std::size_t i = 0; ok && i < expected.size(); ++i) {
            const Trade got = closed_trade(i);
            const auto& want = expected[i];
            const auto cause = got.close_cause == execution::CloseCause::RiskLimit;
            ok = got.is_long && got.qty == 1 && got.pnl == want.pnl && cause == want.by_limit
                && got.entry_time == bars_[want.entry].timestamp
                && got.exit_time == bars_[want.exit].timestamp;
        }
        if (ok) return true;
        std::cerr << "FAIL " << row << ": expected";
        for (const auto& want : expected)
            std::cerr << " [bars " << want.entry << '/' << want.exit << ", net " << want.pnl
                      << (want.by_limit ? ", by the limit]" : "]");
        std::cerr << ", flat; got";
        for (std::size_t i = 0; i < closed_trade_count(); ++i) {
            const Trade got = closed_trade(i);
            std::cerr << " [bars " << got.entry_bar_index << '/' << got.exit_bar_index << ", net "
                      << got.pnl
                      << (got.close_cause == execution::CloseCause::RiskLimit ? ", by the limit]" : "]");
        }
        std::cerr << ", position " << live_position_size() << '\n';
        return false;
    }

    // The bars of the run on which session.isfirstbar is true.
    bool first_bars(const std::string& row, const std::vector<int>& expected) const {
        if (firsts_ == expected) return true;
        std::cerr << "FAIL " << row << ": expected session.isfirstbar on bars";
        for (int bar : expected) std::cerr << ' ' << bar;
        std::cerr << "; got";
        for (int bar : firsts_) std::cerr << ' ' << bar;
        std::cerr << '\n';
        return false;
    }

private:
    void on_source_bar(const Bar&) override {
        const auto call = calls_.at(static_cast<std::size_t>(pine_bar_index()));
        if (session_isfirstbar_) firsts_.push_back(static_cast<int>(seen_));
        ++seen_;
        if (call == Buy) strategy_entry("lot", true);
        if (call == Sell) strategy_close_all();
    }

    std::vector<Bar> bars_;
    std::vector<Action> calls_;
    std::vector<int> firsts_;
    std::size_t seen_ = 0;
    bool dates_taken_ = true;
};

// The first lot loses, so the day loses. The second is held, 90 - 90 = 0,
// until the limit's order trades on bar `exit`.
bool losing_day(const std::string& row, const Hours& hours, int start, const std::vector<int>& later,
                int exit) {
    Chart chart(hours);
    chart.set_pine_risk_max_cons_loss_days(1);
    chart.lose_and_hold(start);
    for (int minute : later) chart.add(minute, 90);
    return chart.trades(row, {{1, 2, -10, false}, {3, exit, 0, true}});
}

// A date's day window and the night that opens in its evening are two days.
// Both lose, so the limit of two is reached when the second day ends.
bool two_losing_days(const char* row, const char* session, int date, const std::vector<int>& later,
                     int exit) {
    Chart chart(session);
    chart.set_pine_risk_max_cons_loss_days(2);
    chart.trip(date + morning, 90);
    chart.lose_and_hold(date + night);
    for (int minute : later) chart.add(minute, 90);
    return chart.trades(row, {{1, 2, -10, false}, {4, 5, -10, false}, {6, exit, 0, true}});
}

// Friday by day, Friday night and Monday by day each lose 90 - 100 = -10.
// Those are three days in a row, so Monday night may not trade.
bool losing_windows() {
    Chart chart(apart);
    chart.set_pine_risk_max_cons_loss_days(3);
    chart.trip(morning, 90);
    chart.trip(night, 90);
    chart.add(saturday, 90);
    chart.add(last_by_night, 90);
    chart.trip(monday + morning, 90);
    chart.trip(monday + night, 90);
    return chart.trades("three losing windows over a weekend",
                        {{1, 2, -10, false}, {4, 5, -10, false}, {9, 10, -10, false}});
}

// A limit reached on Friday night, by 90 - 100 = -10 or by two fills, refuses
// the calls on Saturday. Joined by U it also refuses those by day on Monday;
// after a comma that window is a new day. Monday night always trades again.
bool blocked(const char* row, const char* session, Limit limit, bool new_day_by_day) {
    Chart chart(session);
    std::vector<RoundTrip> expected;
    if (limit == DailyLoss) {
        chart.set_pine_risk_max_intraday_loss(10, false);
        chart.add(night, 100, Buy);
        chart.add(night + 15, 100);
        chart.add(night + 30, 90);
        expected.push_back({1, 2, -10, true});
    } else {
        chart.set_pine_risk_max_intraday_filled_orders(2);
        chart.trip(night, 100);
        expected.push_back({1, 2, 0, false});
    }
    chart.trip(saturday, 100);
    chart.trip(monday + morning, 100);
    chart.trip(monday + night, 100);
    if (new_day_by_day) expected.push_back({7, 8, 0, false});
    expected.push_back({10, 11, 0, false});
    return chart.trades(row, expected);
}

// Two pieces with a date between them that is off, then Tuesday's evening. If
// the second piece is a new session, all three limits begin anew with it.
bool over_a_holiday(const std::string& row, const Hours& hours, int start, int again, bool new_session) {
    // One round trip a day.
    Chart orders(hours);
    orders.set_pine_risk_max_intraday_filled_orders(2);
    orders.trip(start, 100);
    orders.trip(again, 100);
    orders.trip(tuesday + night, 100);
    std::vector<RoundTrip> trips{{1, 2, 0, false}};
    if (new_session) trips.push_back({4, 5, 0, false});
    trips.push_back({7, 8, 0, false});
    bool ok = orders.trades(row + ", filled orders", trips);
    ok &= orders.first_bars(row, new_session ? std::vector<int>{0, 3, 6} : std::vector<int>{0, 6});

    // Each piece loses 94 - 100 = -6. One day would lose 12 by bar 5 and reach
    // the limit of 10. With a new base the script sells on bar 6.
    Chart loss(hours);
    loss.set_pine_risk_max_intraday_loss(10, false);
    loss.trip(start, 94);
    loss.add(again, 100, Buy);
    loss.add(again + 15, 100);
    loss.add(again + 30, 94, Sell);
    loss.add(again + 45, 94);
    ok &= loss.trades(row + ", daily loss",
                      {{1, 2, -6, false}, {4, new_session ? 6 : 5, -6, !new_session}});

    // Both pieces lose. As two days they reach the limit, and Tuesday's evening
    // may not trade. As one day they don't.
    Chart losing(hours);
    losing.set_pine_risk_max_cons_loss_days(2);
    losing.trip(start, 90);
    losing.trip(again, 90);
    losing.trip(tuesday + night, 100);
    std::vector<RoundTrip> lost{{1, 2, -10, false}, {4, 5, -10, false}};
    if (!new_session) lost.push_back({7, 8, 0, false});
    ok &= losing.trades(row + ", losing days", lost);
    return ok;
}

// A bar before the regular opening belongs to the day of its own date. The filled
// orders were recorded on TradingView, the other limits are derived: they have the
// same day.
bool early_bars(const std::string& row, const Hours& hours) {
    constexpr int early = 8 * 60, opening = 9 * 60 + 30;
    // One fill at 08:15 and one at 09:45 reach the limit of two.
    Chart chart(hours);
    chart.set_pine_risk_max_intraday_filled_orders(2);
    chart.add(wednesday + early, 100, Buy);
    chart.add(wednesday + early + 15, 100);
    chart.add(wednesday + opening, 100, Sell);
    chart.add(wednesday + opening + 15, 100);
    chart.trip(wednesday + opening + 30, 100);
    // The same two fills still count after the close. Try again at 19:15,
    // leaving 19:30 and 19:45 for both orders to fill if the limit resets.
    chart.trip(wednesday + 19 * 60 + 15, 100);
    chart.trip(thursday + opening, 100);
    // expectation corrected: Thursday's first bar and fills 7/8/9 -> 10/11/12, because
    // the late attempt adds three bars. Both trips earn 1 * (100 - 100) = 0.
    bool ok = chart.trades(row, {{1, 3, 0, false}, {11, 12, 0, false}});
    ok &= chart.first_bars(row, {0, 10});

    // 94 - 100 = -6 before the opening and -6 after it reach the limit of 10. It
    // stops the script no longer than to the next early bar, where a new day begins.
    Chart loss(hours);
    loss.set_pine_risk_max_intraday_loss(10, false);
    loss.trip(wednesday + early, 94);
    loss.add(wednesday + opening, 100, Buy);
    loss.add(wednesday + opening + 15, 100);
    loss.add(wednesday + opening + 30, 94, Sell);
    loss.trip(thursday + early, 94);
    ok &= loss.trades(row + ", daily loss",
                      {{1, 2, -6, false}, {4, 5, -6, true}, {7, 8, -6, false}});

    // The day that loses before the opening goes on after it. It ends with the next
    // early bar.
    ok &= losing_day(row + ", losing day", hours, wednesday + early,
                     {wednesday + opening, wednesday + opening + 15, thursday + early,
                      thursday + early + 15}, 6);
    return ok;
}

// A Saturday that trades beside hours that leave it out. The limit reached on Friday's evening ends
// with it: the Saturday's day session is a day of its own, like every one behind a comma, whatever
// the run hears of the date.
bool traded_saturday(const char* session) {
    constexpr int evening = 15 * 60, opening = 8 * 60 + 45, close = 13 * 60 + 45;
    constexpr std::int32_t saturday13 = 20010113;
    const auto at = [](int minute) -> std::int64_t { return 979'228'800'000LL + minute * 60'000LL; };
    bool ok = true;
    for (const std::string told : {"nothing said", "a day off", "hours of its own", "all trading days listed"}) {
        std::vector<Special> dates;
        if (told == "a day off") dates = {{saturday13}};
        if (told == "hours of its own") dates = {{saturday13, "1500-0500,0845-1345:1234567"}};
        for (const Limit limit : {DailyLoss, FilledOrders}) {
            Chart chart(Hours{session, dates});
            if (told == "all trading days listed")
                ok &= chart.set_symbol_calendar({{at(evening - saturday), at(close)},
                                                 {at(evening), at(saturday + close)},
                                                 {at(monday + opening), at(monday + close)}});
            // The evening loses 90 - 100 = -10, or has two fills.
            if (limit == DailyLoss) {
                chart.set_pine_risk_max_intraday_loss(10, false);
                chart.add(evening, 100, Buy);
                chart.add(evening + 15, 100);
                chart.add(evening + 30, 90);
            } else {
                chart.set_pine_risk_max_intraday_filled_orders(2);
                chart.trip(evening, 100);
            }
            chart.trip(saturday + opening, 100);
            chart.trip(monday + opening, 100);
            const bool loss = limit == DailyLoss;
            ok &= chart.trades(std::string("a Saturday that trades, ") + session + ", " + told
                                   + (loss ? ", daily loss" : ", filled orders"),
                               {{1, 2, loss ? -10.0 : 0.0, loss}, {4, 5, 0, false}, {7, 8, 0, false}});
        }
    }
    return ok;
}

// Hours without a pause: Sunday's window, which they leave out, ends where Monday's opens. Two fills reach
// the limit in the first one, and it holds up to its last bar and no longer.
bool windows_without_a_pause() {
    constexpr int opening = sunday + 17 * 60;
    Chart chart("1700-1700:23456");
    chart.set_pine_risk_max_intraday_filled_orders(2);
    chart.trip(opening - 90, 100);
    chart.trip(opening - 45, 100);
    chart.trip(opening, 100);
    return chart.trades("Monday's window right behind Sunday's", {{1, 2, 0, false}, {7, 8, 0, false}});
}
} // namespace

int main() {
    // Bars 4 to 10 after the four of the losing day's start, or 7 to 13 after
    // the seven of two losing days.
    const std::vector<int> weekend{before_midnight, saturday, last_by_night, monday + morning,
                                   monday + last_by_day, monday + night, monday + night + 15};
    // Joined by U, the night and Monday's day window are one day: it ends with
    // Monday night's first bar. After a comma the day window is a new day.
    bool ok = losing_day("night joined to the day window", joined, night, weekend, 9);
    ok &= losing_day("night apart from the day window", apart, night, weekend, 7);
    ok &= losing_day("one day window", by_day, morning,
                     {last_by_day, monday + morning, monday + morning + 15}, 5);
    ok &= two_losing_days("Friday by day and by night", joined, 0, weekend, 12);
    // The day that Monday's evening opens is Tuesday's. It ends with the first
    // bar of Tuesday's evening.
    const std::vector<int> by_day_and_evening{tuesday + morning, tuesday + last_by_day,
                                              tuesday + night, tuesday + night + 15};
    ok &= two_losing_days("Monday by day and by night", joined, monday, by_day_and_evening, 9);
    ok &= two_losing_days("Monday by day and in the evening", evenings, monday, by_day_and_evening, 9);
    ok &= losing_windows();
    ok &= blocked("daily loss over a weekend, joined", joined, DailyLoss, false);
    ok &= blocked("daily loss over a weekend, apart", apart, DailyLoss, true);
    ok &= blocked("filled orders over a weekend, joined", joined, FilledOrders, false);
    ok &= blocked("filled orders over a weekend, apart", apart, FilledOrders, true);
    // The Tuesday's own hours name both pieces, and the Monday between them is
    // off. A comma starts another session, U goes on with the same one. The
    // filled orders were recorded on TradingView, the other limits are derived.
    ok &= over_a_holiday("a Tuesday of two nights",
                         {through_the_night, {{monday15}, {tuesday16, "1830F2-1200F1,1830-1700"}}},
                         sunday + night, monday + night, true);
    ok &= over_a_holiday("a Tuesday of a night and a day",
                         {through_the_night, {{monday15}, {tuesday16, "1830F2-0315F1U1015-1700"}}},
                         sunday + night, tuesday + morning, false);
    // Without hours of its own the holiday's piece is a session as well, with
    // session.isfirstbar recorded on both. Derived: a loss in each of them
    // makes two losing days.
    ok &= over_a_holiday("a holiday without hours of its own", {through_the_night, {{monday15}}},
                         sunday + night, monday + night, true);
    ok &= over_a_holiday("a Monday that is only off", {long_monday, {{monday15}}},
                         night, monday + night, true);
    // Joined by U over a night, the evening after the holiday goes on with its
    // session. The flag and the filled orders were recorded on TradingView, the
    // other limits are derived.
    ok &= over_a_holiday("a holiday by day, joined by U", {"1830-0315U1015-1430", {{monday15}}},
                         monday + morning, monday + night, false);
    // Derived too: a session days before its trading date.
    ok &= over_a_holiday("Friday and Monday off, Tuesday begins on Thursday",
                         {long_monday, {{friday12}, {monday15}, {tuesday16, "1830F5-0000F4,1015-1700"}}},
                         thursday_before + night, tuesday + morning, true);
    ok &= over_a_holiday("a Monday that is off and has hours",
                         {long_monday, {{monday15}, {monday15, "1830F3-0315F2"}}},
                         night, monday + night, true);
    ok &= early_bars("early bars of a short day", {"0930-1600", {{wednesday17, "0930-1300"}}});
    ok &= early_bars("early bars of an ordinary day", "0930-1600");
    ok &= early_bars("early bars, hours by weekday", "0930-1600:2356|0930-1300:4");
    ok &= traded_saturday("1500-0500,0845-1345");
    ok &= traded_saturday("1500-0500,0845-1345:23456");
    ok &= windows_without_a_pause();
    return ok ? 0 : 1;
}
