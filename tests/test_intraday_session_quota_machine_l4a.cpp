#include "l4a_native_route_guard.hpp"
#include "order_link_replay.hpp"

#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using Host = pineforge::source::PineStrategyHost;
using Orders = void (*)(Host&);
constexpr std::int64_t minute = 60'000;
constexpr std::int64_t hour = 60 * minute;
constexpr std::int64_t step = 15 * minute;
constexpr double market = std::numeric_limits<double>::quiet_NaN();
constexpr const char* cap_close = "Close Position (Max number of filled orders in one day)";

int failures = 0;
#define CHECK(expr) do { if (!(expr)) { \
    std::cerr << "FAIL " << __LINE__ << " " << #expr << '\n'; ++failures; \
} } while (false)

struct Step {
    std::int64_t time;
    Orders orders = nullptr;
    double price = 100;
    double rise = 0;
};
using Bars = std::vector<Step>;

struct View {
    int closed;
    double position;
    bool flat_after(int count) const { return closed == count && position == 0; }
};

struct Result {
    std::vector<View> before;
    std::vector<Trade> trades;
    View end;
    std::vector<std::string> close_keys;

    bool has_trade(const char* id, std::int64_t time) const {
        for (const auto& trade : trades)
            if (trade.entry_id == id && trade.entry_time == time) return true;
        return false;
    }

    bool closed(const std::string& id, std::int64_t entry,
                const std::string& exit, std::int64_t when) const {
        for (const auto& trade : trades)
            if (trade.entry_id == id && trade.entry_time == entry &&
                trade.exit_id == exit && trade.exit_time == when) return true;
        return false;
    }
};

class Script final : public pineforge::source::PineStrategyHost {
public:
    Script(const Bars& bars, int limit, const source::PineStrategyConfig& config)
        : bars_(bars), limit_(limit) {
        attach_pine_execution_adapter();
        configure_pine_strategy(config);
    }

    View view() const { return {trade_count(), live_position_size()}; }

    void on_source_bar(const Bar&) override {
        set_pine_risk_max_intraday_filled_orders(limit_);
        before.push_back(view());
        const auto orders = bars_.at(pine_bar_index()).orders;
        if (orders) orders(*this);
        for (const auto& order : source::OrderLinkTest::active(link_).machine.orders())
            if (order.close) close_keys.push_back(order.terms.key);
    }

    std::vector<View> before;
    std::vector<std::string> close_keys;

private:
    const Bars& bars_;
    int limit_;
};

std::optional<Result> play(const char* name, const Bars& bars, int limit,
                           const source::PineStrategyConfig& config,
                           const char* session = "24x7", const char* chart = "") {
    Script script(bars, limit, config);
    if (session) script.set_syminfo_session(session);
    if (*chart) script.set_chart_timezone(chart);
    std::vector<Bar> feed;
    for (const auto& b : bars)
        feed.push_back({b.price, b.price + b.rise, b.price, b.price, 1, b.time});
    const int n = static_cast<int>(feed.size());
    script.run(feed.data(), n, "15", "15");
    if (script.last_run_status() != 0 || !script.last_error().empty() ||
        script.script_bars_processed() != n || script.before.size() != bars.size()) {
        std::cerr << "NOT COMPARED: " << name << ", session " << (session ? session : "default")
                  << ", chart " << (*chart ? chart : "default")
                  << ", status " << script.last_run_status() << "/0, error '"
                  << script.last_error() << "'/'', bars " << script.script_bars_processed()
                  << '/' << n << ", calculations " << script.before.size() << '/' << n << '\n';
        ++failures;
        return std::nullopt;
    }
    Result result{std::move(script.before), {}, script.view(), std::move(script.close_keys)};
    for (int i = 0; i < script.trade_count(); ++i) result.trades.push_back(script.get_trade(i));
    return result;
}

source::PineStrategyConfig on_close() {
    source::PineStrategyConfig config;
    config.process_orders_on_close = true;
    config.pyramiding = 3;
    return config;
}

constexpr std::int64_t midnight = 1744243200000LL;
constexpr std::int64_t spent = midnight + 15 * hour;
constexpr std::int64_t reset = midnight + 24 * hour;

void spend_six(Host& s) {
    for (int i = 0; i < 3; ++i) s.strategy_order("buy" + std::to_string(i), true, 1);
    for (int i = 0; i < 3; ++i) s.strategy_order("sell" + std::to_string(i), false, 1);
}

void try_entry(Host& s) { s.strategy_entry("try", true); }
void renew(Host& s) { s.strategy_entry("new day", true); }
void finish(Host& s) { s.strategy_close("new day"); }

bool spent_six(const Result& run, const char* session, const char* chart) {
    // "The buys fill, one after the other, then the sells."
    int pairs = 0;
    for (int i = 0; i < 3; ++i) {
        const auto suffix = std::to_string(i);
        if (run.closed("buy" + suffix, spent, "sell" + suffix, spent)) ++pairs;
    }
    const auto start = run.before[1];
    if (pairs != 3 || !start.flat_after(3)) {
        std::cerr << "NOT COMPARED: " << chart << " session " << (session ? session : "default")
                  << " at 15:00: paired orders " << pairs << "/3, trades " << start.closed
                  << "/3, position " << start.position << "/0\n";
        ++failures;
        return false;
    }
    return true;
}

bool renewed(const Result& run) {
    return run.closed("new day", reset, "Close entry(s) order new day", reset + step) && run.end.flat_after(4);
}

void check_shifted_renewal(const Result& run);

void exchange_day() {
    // Try both the default session and explicit continuous trading.
    const char* sessions[] = {nullptr, "24x7"};
    for (const char* session : sessions) {
        const auto utc = play("exchange day", {{spent, spend_six}, {midnight + 21 * hour, try_entry},
                              {reset, renew}, {reset + step, finish}}, 6, on_close(), session);
        if (utc && spent_six(*utc, session, "default")) {
            // "Calls made after it don't trade, for the rest of the run or, with the daily limits, of the day;"
            CHECK(utc->before[2].flat_after(3));
            CHECK(renewed(*utc)); // "The next session starts again."
        }

        const auto shifted = play("exchange day", {{spent, spend_six}, {spent + 45 * minute, try_entry},
                                  {midnight + 16 * hour, try_entry}, {reset, renew},
                                  {reset + step, finish}}, 6, on_close(), session, "Asia/Taipei");
        if (shifted && spent_six(*shifted, session, "Asia/Taipei")) {
            // "Calls made after it don't trade, for the rest of the run or, with the daily limits, of the day;"
            CHECK(shifted->before[2].flat_after(3));
            // "A symbol that trades around the clock begins its day on the 00:00 UTC bar where
            // its exchange keeps UTC (another zone is not read)."
            CHECK(shifted->before[3].flat_after(3));
            check_shifted_renewal(*shifted);
        }
    }
}

constexpr std::int64_t first_day = 101 * 24 * hour;
constexpr std::int64_t next_day = 102 * 24 * hour;
constexpr std::int64_t entry_time = first_day + 15 * hour;
constexpr std::int64_t close_time = entry_time + step;
constexpr std::int64_t after = close_time + step;

void open_first(Host& s) { s.strategy_entry("first", false); }
void close_first(Host& s) { s.strategy_close("first"); }
void owner(Host& s) { s.strategy_entry("owner", true); }
void later(Host& s) { s.strategy_order("later", true, 1); }

// The close comes first. Both it and the opposite entry buy, so the
// entry cannot get ahead of the close and turn the short on its own.
void continue_close(Host& s) {
    close_first(s);
    owner(s);
}

void resting_entry(Host& s) {
    close_first(s);
    s.strategy_entry("owner", true, market, 101);
}

Bars quota_bars(Orders at_close, Orders next = later) {
    Bars bars;
    for (int i = 7; i > 0; --i) bars.push_back({entry_time - i * step});
    bars.push_back({entry_time, open_first});
    bars.push_back({close_time, at_close});
    bars.push_back({after, next});
    bars.push_back({after + step});
    return bars;
}

bool first_closed(const Result& run) {
    return run.closed("first", entry_time, "Close entry(s) order first", close_time);
}

bool capped(const Result& run, const char* id, std::int64_t entry, std::int64_t exit) {
    for (const auto& trade : run.trades)
        if (trade.entry_id == id && trade.entry_time == entry && trade.qty == 1 &&
            trade.is_long && trade.exit_time == exit && trade.exit_comment == cap_close)
            return true;
    return false;
}

bool no_later_fill(const Result& run) {
    return run.before[9].position == run.end.position && run.before[9].closed == run.end.closed;
}

void ownership_and_continuation() {
    const auto plain = play("named close", quota_bars(close_first), 2, on_close());
    const auto continued = play("continuation", quota_bars(continue_close, owner), 2, on_close());
    const auto queued = play("queued retry", quota_bars([](Host& s) {
        continue_close(s);
        s.strategy_entry("again", true);
    }), 2, on_close());
    // At three the short, its close and the waiting buy each count once.
    const auto debit = play("third slot", quota_bars(continue_close), 3, on_close());
    const auto replacement = play("replacement", quota_bars([](Host& s) {
        continue_close(s);
        s.strategy_cancel("owner");
        s.strategy_order("replacement", true, 1);
    }), 2, on_close());

    auto waiting = quota_bars(resting_entry);
    waiting[9].rise = 2; // The first price through 101 is on bar 9.
    const auto other_bar = play("later bar", waiting, 2, on_close());
    waiting[9].time = next_day;
    waiting[10].time = next_day + step;
    const auto other_day = play("later day", waiting, 2, on_close());

    const auto intervening = play("intervening fill", quota_bars([](Host& s) {
        close_first(s);
        s.strategy_order("between", true, 1);
        owner(s);
    }), 2, on_close());

    if (plain) {
        // "With orders on the close a second round follows at this price;"
        CHECK(plain->before[8].position == -1 && plain->before[8].closed == 0);
        CHECK(first_closed(*plain) && plain->before[9].flat_after(1)); // "every filled order counts once."
        // "Calls made after it don't trade, for the rest of the run or, with the daily limits, of the day;"
        CHECK(plain->end.flat_after(1));
    }
    // "A collected order trades what it was collected with, even if its lot has gone
    // meanwhile; only its group can take it away."
    if (continued)
        CHECK(first_closed(*continued) && continued->has_trade("owner", close_time));
    // "What carries the id goes: the order, the exit call, and every exit of it,
    // also one that an ended call has left behind."
    // "The buys fill, one after the other, then the sells."
    if (replacement)
        CHECK(!replacement->has_trade("owner", close_time) &&
              capped(*replacement, "replacement", close_time, after));
    // "A limit that's reached withdraws nothing: waiting orders stay, trade later
    // and may open a position that no rule closes again."
    if (other_bar)
        CHECK(other_bar->before[9].position == 1 && !other_bar->has_trade("owner", after));
    // "The next session starts again."
    if (other_day)
        CHECK(first_closed(*other_day) && other_day->before[9].position == 1 &&
              capped(*other_day, "later", next_day, next_day + step));
    // "The buys fill, one after the other, then the sells."
    if (intervening)
        CHECK(capped(*intervening, "between", close_time, after) &&
              capped(*intervening, "owner", close_time, after));

    const auto check_later_buy = [](const Result& run, const char* name, View expected) {
        const int before = failures;
        // "The closing order is sent at the fill that reaches the number and trades
        // where a margin call found at that fill would."
        CHECK(first_closed(run) && run.before[9].position == expected.position);
        // "Its order is made at the look of a halt, or when its turn comes if it
        // was found after a lot: for at most what is held then."
        CHECK(run.before[9].closed == expected.closed);
        // "Calls made after it don't trade, for the rest of the run or, with the daily limits, of the day;"
        CHECK(no_later_fill(run));
        if (before != failures)
            std::cerr << name << " before later buy: closed trades "
                      << run.before[9].closed << '/' << expected.closed << ", position "
                      << run.before[9].position << '/' << expected.position << '\n';
    };
    // "A limit that's reached withdraws nothing: waiting orders stay, trade later
    // and may open a position that no rule closes again."
    if (replacement) check_later_buy(*replacement, "replacement", {2, 0});
    if (other_bar) check_later_buy(*other_bar, "later bar", {1, 1});
    if (intervening) check_later_buy(*intervening, "intervening fill", {3, 0});

    // "The closing order is sent at the fill that reaches the number and trades
    // where a margin call found at that fill would."
    if (continued)
        CHECK(capped(*continued, "owner", close_time, after));
    // "every filled order counts once."
    if (continued && debit)
        CHECK(continued->before[9].flat_after(2) && first_closed(*debit) && debit->before[9].flat_after(2) &&
              capped(*debit, "owner", close_time, after) && !debit->has_trade("later", after) &&
              debit->end.flat_after(2));
    // "A collected order trades what it was collected with, even if its lot has gone
    // meanwhile; only its group can take it away."
    if (queued)
        CHECK(first_closed(*queued) && capped(*queued, "owner", close_time, after) &&
              capped(*queued, "again", close_time, after) && queued->end.flat_after(3));
    // "Calls made after it don't trade, for the rest of the run or, with the daily limits, of the day;"
    if (continued)
        CHECK(!continued->has_trade("owner", after) && continued->end.flat_after(2));
}

// Without orders on the close these calls fill at the next open. Keep
// the opening on bar 7 and the close on bar 8, as in the closing runs.
Bars opening_batch(Orders orders) {
    auto bars = quota_bars(nullptr);
    bars[6].orders = open_first;
    bars[7].orders = orders;
    return bars;
}

void decline_other(Host& s) {
    close_first(s);
    s.strategy_order("other", true, 4);
}

void declined_and_expired() {
    // Four units fit at 100. Against the held short the fill must fund
    // three units, so a gap to 150 exceeds 410 / 3. One unit still fits.
    auto config = on_close();
    config.process_orders_on_close = false;
    config.initial_capital = 410;
    auto other = opening_batch([](Host& s) {
        decline_other(s);
        owner(s);
    });
    other[8].price = 150;
    const auto spared = play("unrelated refusal", other, 2, config);
    auto both = opening_batch([](Host& s) {
        decline_other(s);
        s.strategy_entry("owner", true, market, market, 4);
    });
    both[8] = {close_time, owner, 150};
    const auto declined = play("owner refusal", both, 2, config);

    // "The closing order is sent at the fill that reaches the number and trades
    // where a margin call found at that fill would."
    if (spared)
        CHECK(first_closed(*spared) && capped(*spared, "owner", close_time, close_time) &&
              spared->end.flat_after(2));
    if (declined) {
        // "every filled order counts once."
        CHECK(first_closed(*declined) && declined->before[9].flat_after(1));
        // "If the test fails, nothing fills, the order is gone, its cancel group
        // with it, and the exits it had put to sleep stay asleep."
        CHECK(declined->before[8].flat_after(1));
        // "Calls made after it don't trade, for the rest of the run or, with the daily limits, of the day;"
        CHECK(declined->end.flat_after(1));
    }

    // The close fills at 100. The same bar reaches the buy stop at 101
    // only after the round at the open has ended.
    auto batch = opening_batch(resting_entry);
    batch[8].rise = 2;
    // "A limit that's reached withdraws nothing: waiting orders stay, trade later
    // and may open a position that no rule closes again."
    if (const auto expired = play("expired batch", batch, 2, config))
        CHECK(first_closed(*expired) && expired->before[8].closed == 1 &&
              expired->before[8].position == 1);
}

void two_closes() {
    // Carry one lot in so two different closes can fill after just one
    // opening today. Both buys are already in the queue.
    auto bars = quota_bars([](Host& s) {
        s.strategy_close("carry", "", market, market, false, 1);
        s.strategy_close("first", "", market, market, false, 2);
        CHECK(s.pending_order_count() == 2);
        owner(s);
        s.strategy_entry("second", true);
    });
    for (int i = 0; i < 7; ++i) bars[i].time = first_day - (7 - i) * step;
    bars[6].orders = [](Host& s) { s.strategy_entry("carry", false); };
    const auto twice = play("two closes", bars, 2, on_close());
    if (!twice) return;
    // "The scope is the open lots of the id, for close_all every lot."
    CHECK(twice->closed("carry", first_day - step, "Close entry(s) order carry", close_time) && first_closed(*twice));
    // "A collected order trades what it was collected with, even if its lot has gone
    // meanwhile; only its group can take it away."
    CHECK(capped(*twice, "owner", close_time, after) && twice->before[9].position == 0);
    // "The closing order is sent at the fill that reaches the number and trades
    // where a margin call found at that fill would."
    CHECK(capped(*twice, "second", close_time, after) && twice->end.flat_after(4));

    // The same two lots close at separate written sites before the buys.
    bars[8].orders = [](Host& s) {
        s.strategy_close("carry", "", market, market, false, 1);
        s.strategy_close("first", "", market, market, false, 2);
        CHECK(s.pending_order_count() == 2);
        owner(s);
        s.strategy_entry("second", true);
    };
    const auto sites = play("two close sites", bars, 2, on_close());
    if (!sites) return;
    if (sites->close_keys.size() != 2) {
        std::cerr << "NOT COMPARED: working closes " << sites->close_keys.size() << "/2\n";
        ++failures;
        return;
    }
    CHECK(sites->close_keys[0] == "Close entry(s) order strategy.close_0");
    CHECK(sites->close_keys[1] == "Close entry(s) order strategy.close_1");
    CHECK(sites->closed("carry", first_day - step, "Close entry(s) order carry", close_time) && first_closed(*sites));
    CHECK(sites->end.flat_after(4));
}

void renewal() {
    const auto same_day = play("same day", quota_bars([](Host& s) {
        close_first(s);
        s.set_pine_risk_max_intraday_filled_orders(2);
        owner(s);
    }), 2, on_close());
    auto bars = quota_bars(resting_entry);
    bars[9] = {next_day, [](Host& s) { s.strategy_order("second", true, 1); }, 100, 2};
    bars[10] = {next_day + step, later};
    bars.push_back({next_day + 2 * step});
    const auto fresh = play("renewal", bars, 2, on_close());
    // "A collected order trades what it was collected with, even if its lot has gone
    // meanwhile; only its group can take it away."
    if (same_day)
        CHECK(first_closed(*same_day) && same_day->has_trade("owner", close_time));
    if (!fresh) return;
    // "A limit that's reached withdraws nothing: waiting orders stay, trade later
    // and may open a position that no rule closes again."
    CHECK(first_closed(*fresh) && fresh->before[9].closed == 1 && fresh->before[9].position == 1);
    CHECK(fresh->has_trade("second", next_day)); // "The next session starts again."
    // "Calls made after it don't trade, for the rest of the run or, with the daily limits, of the day;"
    CHECK(!fresh->has_trade("later", next_day + step) && fresh->end.position == 0);
    // "The closing order is sent at the fill that reaches the number and trades
    // where a margin call found at that fill would."
    CHECK(capped(*fresh, "owner", next_day, next_day + step));
    // "every filled order counts once."
    CHECK(capped(*fresh, "second", next_day, next_day + step) && fresh->end.flat_after(3));
}

void check_shifted_renewal(const Result& run) {
    CHECK(renewed(run)); // "The next session starts again."
}
} // namespace

int main() {
    exchange_day();
    ownership_and_continuation();
    declined_and_expired();
    two_closes();
    renewal();
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
