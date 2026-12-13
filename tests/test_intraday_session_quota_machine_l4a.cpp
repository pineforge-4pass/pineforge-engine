#include "l4a_native_route_guard.hpp"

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
    }

    std::vector<View> before;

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
    Result result{std::move(script.before), {}, script.view()};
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
    // Three distinct round trips at 15:00, derived from the rule, not measured.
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
    return run.closed("new day", reset, "__close__new day", reset + step) && run.end.flat_after(4);
}

void check_shifted_renewal(const Result& run);

void exchange_day() {
    // Leave the symbol unconfigured or declare continuous trading explicitly.
    const char* sessions[] = {nullptr, "24x7"};
    for (const char* session : sessions) {
        const auto utc = play("exchange day", {{spent, spend_six}, {midnight + 21 * hour, try_entry},
                              {reset, renew}, {reset + step, finish}}, 6, on_close(), session);
        if (utc && spent_six(*utc, session, "default")) {
            CHECK(utc->before[2].flat_after(3)); // derived from the rule, not measured
            CHECK(renewed(*utc)); // derived from the rule, not measured
        }

        const auto shifted = play("exchange day", {{spent, spend_six}, {spent + 45 * minute, try_entry},
                                  {midnight + 16 * hour, try_entry}, {reset, renew},
                                  {reset + step, finish}}, 6, on_close(), session, "Asia/Taipei");
        if (shifted && spent_six(*shifted, session, "Asia/Taipei")) {
            CHECK(shifted->before[2].flat_after(3)); // derived from the rule, not measured
            // expectation corrected: renewed -> still spent, because chart midnight is not exchange midnight.
            CHECK(shifted->before[3].flat_after(3)); // derived from the rule, not measured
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
    return run.closed("first", entry_time, "__close__first", close_time);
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
    // At two the cap is already spent either way. At three an extra
    // debit would close the owner before the next order can be placed.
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
        CHECK(plain->before[8].position == -1 && plain->before[8].closed == 0); // derived from the rule, not measured
        CHECK(first_closed(*plain) && plain->before[9].flat_after(1)); // derived from the rule, not measured
        CHECK(plain->end.flat_after(1)); // derived from the rule, not measured
    }
    if (continued)
        CHECK(first_closed(*continued) && continued->has_trade("owner", close_time)); // derived from the rule, not measured
    if (replacement)
        CHECK(first_closed(*replacement) && replacement->before[9].flat_after(1)); // derived from the rule, not measured
    if (other_bar)
        CHECK(first_closed(*other_bar) && other_bar->before[9].flat_after(1)); // derived from the rule, not measured
    if (other_day)
        CHECK(first_closed(*other_day) && other_day->before[9].position == 1 &&
              capped(*other_day, "later", next_day, next_day + step)); // derived from the rule, not measured
    if (intervening)
        CHECK(intervening->has_trade("between", close_time) &&
              !intervening->has_trade("owner", close_time)); // derived from the rule, not measured

    // A later buy tests the latch independently of the preceding trade count.
    const auto wrong_owner = [](const Result& run, const char* id, std::int64_t time, int count) {
        const int before = failures;
        CHECK(first_closed(run) && !run.has_trade(id, time) && run.before[9].position == 0); // derived from the rule, not measured
        CHECK(run.before[9].closed == count); // derived from the rule, not measured
        CHECK(no_later_fill(run)); // derived from the rule, not measured
        if (before != failures)
            std::cerr << "Wrong owner: " << id << " at " << time << ", closed trades "
                      << run.before[9].closed << '/' << count << ", position "
                      << run.before[9].position << "/0\n";
    };
    if (replacement) wrong_owner(*replacement, "replacement", close_time, 1);
    if (other_bar) wrong_owner(*other_bar, "owner", after, 1);
    if (intervening) wrong_owner(*intervening, "owner", close_time, 2); // Includes the intervening trade.

    if (continued)
        CHECK(capped(*continued, "owner", close_time, after)); // derived from the rule, not measured
    if (continued && debit)
        CHECK(continued->before[9].flat_after(2) && first_closed(*debit) && debit->before[9].position == 1 &&
              capped(*debit, "later", after, after + step)); // derived from the rule, not measured
    if (queued)
        CHECK(first_closed(*queued) && capped(*queued, "owner", close_time, after) &&
              !queued->has_trade("again", close_time) && queued->end.flat_after(2)); // derived from the rule, not measured
    if (continued)
        CHECK(!continued->has_trade("owner", after) && continued->end.flat_after(2)); // derived from the rule, not measured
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

    if (spared)
        CHECK(first_closed(*spared) && capped(*spared, "owner", close_time, close_time) &&
              spared->end.flat_after(2)); // derived from the rule, not measured
    if (declined) {
        CHECK(first_closed(*declined) && declined->before[9].flat_after(1)); // derived from the rule, not measured
        CHECK(declined->before[8].flat_after(1)); // derived from the rule, not measured
        CHECK(declined->end.flat_after(1)); // derived from the rule, not measured
    }

    // The close fills at 100. The same bar reaches the buy stop at 101
    // only after the round at the open has ended.
    auto batch = opening_batch(resting_entry);
    batch[8].rise = 2;
    if (const auto expired = play("expired batch", batch, 2, config))
        CHECK(first_closed(*expired) && expired->before[8].flat_after(1)); // derived from the rule, not measured
}

void uncounted_close() {
    // Carry one lot in so two different closes can fill after just one
    // opening today. Neither close may give a waiting buy another slot.
    auto bars = quota_bars([](Host& s) {
        s.strategy_close("carry");
        close_first(s);
        owner(s);
        s.strategy_entry("second", true);
    });
    for (int i = 0; i < 7; ++i) bars[i].time = first_day - (7 - i) * step;
    bars[6].orders = [](Host& s) { s.strategy_entry("carry", false); };
    const auto twice = play("two closes", bars, 2, on_close());
    if (!twice) return;
    CHECK(twice->closed("carry", first_day - step, "__close__carry", close_time) && first_closed(*twice)); // derived from the rule, not measured
    CHECK(!twice->has_trade("owner", close_time) && twice->before[9].position == 0); // derived from the rule, not measured
    CHECK(!twice->has_trade("second", close_time) && twice->end.flat_after(2)); // derived from the rule, not measured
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
    if (same_day)
        CHECK(first_closed(*same_day) && same_day->has_trade("owner", close_time)); // derived from the rule, not measured
    if (!fresh) return;
    CHECK(first_closed(*fresh) && fresh->before[9].closed == 1 && fresh->before[9].position == 1); // derived from the rule, not measured
    CHECK(fresh->has_trade("second", next_day)); // derived from the rule, not measured
    CHECK(!fresh->has_trade("later", next_day + step) && fresh->end.position == 0); // derived from the rule, not measured
    CHECK(capped(*fresh, "owner", next_day, next_day + step)); // derived from the rule, not measured
    CHECK(capped(*fresh, "second", next_day, next_day + step) && fresh->end.flat_after(3)); // derived from the rule, not measured
}

void check_shifted_renewal(const Result& run) {
    CHECK(renewed(run)); // derived from the rule, not measured
}
} // namespace

int main() {
    exchange_day();
    ownership_and_continuation();
    declined_and_expired();
    uncounted_close();
    renewal();
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
