#include <pineforge/native_calendar.hpp>
#include <pineforge/source/magnifier_intrabars.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <vector>

// Made-up prices. The market trades Monday to Friday and, once, a short
// session on a Sunday. Its hours name no days; the bars show that Sunday.
namespace {
using namespace pineforge;
using Stamp = std::int64_t;
constexpr Stamp minute = 60'000;
constexpr int quarter = 15, minutes = 4 * quarter;
constexpr char hours[] = "0915-1530", named[] = "0915-1530:23456";
constexpr Stamp friday = native_calendar::native_civil_days(2030, 1, 4) * kMsPerDay + 555 * minute;
constexpr Stamp sunday = friday + 2 * kMsPerDay, monday = sunday + kMsPerDay;

struct Print { int at; double open, high, low, close; };

// Four chart bars in minutes. Between two prints the price stands still.
void add_day(std::vector<Bar>& feed, Stamp open, const std::vector<Print>& prints) {
    double last = 100;
    for (int m = 0; m < minutes; ++m) {
        Bar bar{last, last, last, last, 1, open + m * minute};
        for (const auto& p : prints)
            if (p.at == m) bar = {p.open, p.high, p.low, p.close, 1, bar.timestamp};
        last = bar.close;
        feed.push_back(bar);
    }
}

std::vector<Bar> three_days(const std::vector<Print>& prints) {
    std::vector<Bar> feed;
    add_day(feed, friday, {});
    add_day(feed, sunday, prints);
    add_day(feed, monday, prints);
    return feed;
}

enum class Orders { None, Bracket, OneFillADay };

struct Host final : source::PineStrategyHost {
    struct Row { Stamp at; double close; bool new_day, new_pair; Bar daily; bool market, first, last; };
    std::vector<Row> rows;
    Orders orders;

    explicit Host(Orders kind, const char* session = hours) : orders(kind) {
        source::PineStrategyConfig config{};
        config.initial_capital = 1'000'000;
        config.src_series_active = true;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session(session);
        set_syminfo_type("stock");
        set_syminfo_mintick(1);
        if (orders == Orders::OneFillADay) set_pine_risk_max_intraday_filled_orders(1);
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar&, bool) override {}
    void on_source_bar(const Bar& bar) override {
        const auto at = bar.timestamp;
        const auto changed = [&](const char* tf) {
            return !rows.empty() && tf_change(rows.back().at, at, tf, syminfo_.timezone, syminfo_.session);
        };
        const bool new_day = changed("D"), new_pair = changed("2D");
        rows.push_back({at, bar.close, new_day, new_pair, security_eval_states_.front().aggregator.current(),
                        session_ismarket_, session_isfirstbar_, session_islastbar_});
        // Buy at the second bar's open. The bracket works from the third bar.
        for (const auto open : {friday, sunday, monday}) {
            if (orders == Orders::None || (orders == Orders::Bracket && open == friday)) continue;
            if (at == open) strategy_entry("in", true, na<double>(), na<double>(), 1);
            if (orders == Orders::Bracket && at == open + quarter * minute) strategy_exit("out", "in", 110, 95);
        }
    }
};

bool run(const char* name, Host& host, const std::vector<Print>& prints) {
    const auto feed = three_days(prints);
    host.run(feed.data(), static_cast<int>(feed.size()), "1", "15", true);
    if (!host.last_run_status() && host.last_error().empty() && host.rows.size() == 12) return true;
    std::cerr << name << " NOT COMPARED: expected status 0, no error and 12 bars, got "
              << host.last_run_status() << ", '" << host.last_error() << "' and " << host.rows.size() << '\n';
    return false;
}

std::vector<Bar> smaller_bars(const std::vector<Bar>& feed, const char* session, Stamp open) {
    std::vector<Bar> day;
    for (auto bar : source::tradingview_magnifier_bars(feed.data(), static_cast<int>(feed.size()),
                                                       "1", "15", session, "UTC")) {
        bar.timestamp -= open;
        if (bar.timestamp >= 0 && bar.timestamp < minutes * minute) day.push_back(bar);
    }
    return day;
}

bool same_smaller_bars(const std::vector<Bar>& feed) {
    const auto got = smaller_bars(feed, hours, sunday), want = smaller_bars(feed, hours, monday);
    bool same = got.size() == want.size() && want.size() == minutes / 2;
    for (std::size_t i = 0; same && i < want.size(); ++i)
        same = got[i].timestamp == want[i].timestamp && got[i].open == want[i].open
            && got[i].high == want[i].high && got[i].low == want[i].low
            && got[i].close == want[i].close && got[i].volume == want[i].volume;
    if (!same) std::cerr << "smaller bars FAIL: expected Monday's 30 on Sunday, got "
                         << got.size() << " and Monday " << want.size() << '\n';
    return same;
}

// Hours that name their days leave the Sunday without smaller bars. For the script it is a day like any other,
// because its bars show that it trades. Expectation corrected: no word of the session was true on it.
bool named_days_exclude(const std::vector<Print>& prints) {
    const auto got = smaller_bars(three_days(prints), named, sunday);
    bool ok = got.empty();
    if (!ok) std::cerr << "named days FAIL: expected no smaller bars on Sunday, got " << got.size() << '\n';
    Host host(Orders::None, named);
    if (!run("named days", host, prints)) return false;
    for (std::size_t i = 4; i < 8; ++i) {
        const auto& row = host.rows[i];
        if (row.market && row.first == (i == 4) && row.last == (i == 7)) continue;
        std::cerr << "named days FAIL at bar " << i << ": expected market/first/last 1/" << (i == 4) << '/'
                  << (i == 7) << ", got " << row.market << '/' << row.first << '/' << row.last << '\n';
        ok = false;
    }
    return ok;
}

bool exits(const char* name, const std::vector<Print>& prints, double want) {
    Host host(Orders::Bracket);
    if (!run(name, host, prints)) return false;
    if (host.trade_count() != 2) {
        std::cerr << name << " FAIL: expected two closed trades, got " << host.trade_count() << '\n';
        return false;
    }
    const double special = host.get_trade(0).exit_price, regular = host.get_trade(1).exit_price;
    if (special == want && regular == want) return true;
    std::cerr << name << " FAIL: expected Sunday/Monday exits " << want << '/' << want
              << ", got " << special << '/' << regular << '\n';
    return false;
}

// The limit closes the position at its first fill and refuses that day's
// next order. A Sunday inside another day would lose its trade.
bool own_fill_count() {
    Host host(Orders::OneFillADay);
    if (!run("own fill count", host, {})) return false;
    bool ok = host.trade_count() == 3;
    int i = 0;
    for (const auto open : {friday, sunday, monday})
        if (ok) ok = host.get_trade(i++).entry_time == open + quarter * minute;
    if (!ok) std::cerr << "own fill count FAIL: expected one trade each on Friday, Sunday and Monday, got "
                       << host.trade_count() << '\n';
    return ok;
}

// Quarter hours of a full day, the same prices every day.
bool hourly_groups() {
    std::vector<Bar> feed;
    for (const auto open : {friday, sunday, monday})
        for (int i = 0; i < 25; ++i)
            feed.push_back({100. + i, 100. + i, 100. + i, 100. + i, 1, open + i * quarter * minute});
    Host host(Orders::None);
    host.run(feed.data(), static_cast<int>(feed.size()), "15", "60", false);
    bool ok = !host.last_run_status() && host.last_error().empty() && host.rows.size() == 21;
    for (std::size_t i = 0; ok && i < 7; ++i) {
        const auto &usual = host.rows[i], &special = host.rows[i + 7];
        ok = special.at - sunday == usual.at - friday && special.close == usual.close;
    }
    if (!ok) std::cerr << "hourly bars FAIL: expected Friday's 7 bars again on Sunday, got " << host.rows.size()
                       << " bars in three days, error '" << host.last_error() << "'\n";
    return ok;
}

bool own_day(const char* name, const std::vector<Print>& prints, bool listed_holiday) {
    Host host(Orders::None);
    if (listed_holiday && !host.add_session_holiday(20300108)) {
        std::cerr << name << " NOT COMPARED: the holiday was refused\n";
        return false;
    }
    if (!run(name, host, prints)) return false;
    const auto& got = host.rows[7].daily;
    bool ok = got.open == 100 && got.high == 111 && got.low == 85 && got.close == 111;
    if (!ok) std::cerr << name << " FAIL: expected Sunday's daily bar 100/111/85/111, got " << got.open << '/'
                       << got.high << '/' << got.low << '/' << got.close << '\n';
    for (std::size_t i = 0; i < host.rows.size(); ++i) {
        const bool want = i == 4 || i == 8;
        if (host.rows[i].new_day == want) continue;
        std::cerr << name << " FAIL at bar " << i << ": expected a new day " << want << '\n';
        ok = false;
    }
    for (std::size_t i = 4; i < 8; ++i) {
        const auto& row = host.rows[i];
        if (row.market && row.first == (i == 4) && row.last == (i == 7)) continue;
        std::cerr << name << " FAIL at bar " << i << ": expected market/first/last 1/" << (i == 4) << '/'
                  << (i == 7) << ", got " << row.market << '/' << row.first << '/' << row.last << '\n';
        ok = false;
    }
    if (listed_holiday) return ok;
    // January's dates are 1, 2, 3 and 4, then the Sunday: 1+2, 3+4, 6+7.
    for (std::size_t i = 0; i < host.rows.size(); ++i) {
        if (host.rows[i].new_pair == (i == 4)) continue;
        std::cerr << name << " FAIL at bar " << i << ": expected a new two-day period " << (i == 4) << '\n';
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    // The third chart bar opens at 100, falls to 85 and only then rises to
    // 111. Its own shape would visit the nearer high first and sell at 110.
    const std::vector<Print> fall_first{{32, 100, 100, 85, 90}, {36, 90, 111, 90, 111}};
    // One smaller bar closes at 105 and the next one opens at 115.
    const std::vector<Print> jump{{34, 100, 105, 100, 105}, {36, 115, 118, 114, 116}};
    bool ok = same_smaller_bars(three_days(fall_first));
    ok &= named_days_exclude(fall_first);
    ok &= exits("stop before limit", fall_first, 95);
    ok &= exits("limit across a jump", jump, 115);
    ok &= own_day("own day", fall_first, false);
    ok &= own_day("own day beside a listed holiday", fall_first, true);
    ok &= own_fill_count();
    ok &= hourly_groups();
    return ok ? 0 : 1;
}
