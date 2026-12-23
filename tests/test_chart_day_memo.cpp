// The Pine layer keeps facts of a run and the lookup index of its lists with
// the consumer (NativeExecutionConsumer::set_host_cache). What it keeps must
// change nothing: with the cache off every read computes, and the two runs
// are equal.
//
// Seeded strategies run on UTC and zoned charts with no risk rule, a loss
// limit of the day (percent and cash), a limit of losing days, a limit of
// fills and all of them: 15 m bars across a DST change and a month end, 60 m
// charts over 15 m input with the magnifier off and on, and daily bars.
// Compared are the source layer's fold at every source callback
// (hash_host_extension: the day, the risk state, every queue), the trades, the
// final hash and the report's statistics; and every report's statistics equal
// a plain walk over the run's own equity curve
// (tests/equity_stats_reference.hpp).
#include <pineforge/metrics.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../src/native_execution_consumer.hpp"
#include "equity_stats_reference.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

int failures = 0;
long long checks = 0;

std::map<int, long long> failed_lines;  // a failing CHECK's line -> its failures

#define CHECK(cond)                                                             \
    do {                                                                        \
        ++checks;                                                               \
        if (!(cond)) {                                                          \
            ++failed_lines[__LINE__];                                           \
            if (++failures <= 25)                                               \
                std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                       \
    } while (0)

#if defined(__SANITIZE_ADDRESS__)
constexpr std::int64_t kStride = 15;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
constexpr std::int64_t kStride = 15;
#else
constexpr std::int64_t kStride = 1;
#endif
#else
constexpr std::int64_t kStride = 1;
#endif

constexpr std::int64_t kSecond = 1000;
constexpr std::int64_t kMinute = 60 * kSecond;
constexpr std::int64_t kHour = 60 * kMinute;
constexpr std::int64_t kDay = 24 * kHour;

constexpr std::uint64_t kExecutionHash = 0x5eed1234abcd0d2dull;

enum class Rule { None, LossPercent, LossCash, LossDays, Cap, All };

struct RunCase {
    std::string zone;
    Rule rule;
    std::int64_t start;
    std::int64_t step;
    int bars;
    std::string script_tf;  // empty: the input's own
    bool magnifier;
    std::uint64_t seed;
};

class LedgerHost final : public source::PineStrategyHost {
public:
    LedgerHost(const RunCase& c, bool keep) : mix_(c.seed | 1) {
        as_native_consumer(execution_consumer()).set_host_cache(keep);
        attach_pine_execution_adapter();
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.25);
        set_chart_timezone(c.zone);
        source::PineStrategyConfig config;
        config.initial_capital = 10000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 4.0;
        config.pyramiding = 2;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = 0.5;
        configure_pine_strategy(config);
        if (c.rule == Rule::LossPercent || c.rule == Rule::All)
            set_pine_risk_max_intraday_loss(1.5, true);
        if (c.rule == Rule::LossCash) set_pine_risk_max_intraday_loss(120.0, false);
        if (c.rule == Rule::LossDays || c.rule == Rule::All) set_pine_risk_max_cons_loss_days(2);
        if (c.rule == Rule::Cap || c.rule == Rule::All) set_pine_risk_max_intraday_filled_orders(5);
    }

    std::uint64_t broker_state_hash_projection() const override {
        return broker_state_hash_from_execution_hash(kExecutionHash);
    }

    void on_source_bar(const Bar& bar) override {
        BrokerStateHashSink f;
        hash_host_extension(f);
        const auto book = physical_position();
        f.d(book.signed_units);
        f.d(book.average_price);
        f.u(book.lot_count);
        f.i(pending_order_count());
        folds.push_back(f.h);
        script(bar);
    }

    std::vector<std::uint64_t> folds;

private:
    std::uint64_t draw() {
        mix_ ^= mix_ << 13;
        mix_ ^= mix_ >> 7;
        mix_ ^= mix_ << 17;
        return mix_;
    }

    void script(const Bar& bar) {
        const std::uint64_t roll = draw() % 100;
        const double held = live_position_size();
        if (roll < 22) {
            const bool is_long = draw() % 2 == 0;
            strategy_entry(is_long ? "L" : "S", is_long);
        } else if (roll < 30 && held != 0.0) {
            strategy_close(held > 0.0 ? "L" : "S");
        } else if (roll < 40 && held != 0.0) {
            const double reach = 0.25 * static_cast<double>(1 + draw() % 12);
            const double limit = held > 0.0 ? bar.close + reach : bar.close - reach;
            const double stop = held > 0.0 ? bar.close - reach : bar.close + reach;
            strategy_exit("X", held > 0.0 ? "L" : "S", limit, stop);
        } else if (roll < 43) {
            strategy_close_all();
        }
    }

    std::uint64_t mix_;
};

std::vector<Bar> tape(const RunCase& c) {
    std::vector<Bar> bars;
    std::uint64_t mix = c.seed * 0x9e3779b97f4a7c15ull + 7;
    double price = 400.0;
    for (int i = 0; i < c.bars; ++i) {
        mix ^= mix << 13; mix ^= mix >> 7; mix ^= mix << 17;
        const double move = 0.25 * static_cast<double>(static_cast<int>(mix % 41) - 20);
        mix ^= mix << 13; mix ^= mix >> 7; mix ^= mix << 17;
        const double wick = 0.25 * static_cast<double>(1 + mix % 16);
        const double open = price;
        const double close = std::max(10.0, price + move);
        const double high = std::max(open, close) + wick;
        const double low = std::max(1.0, std::min(open, close) - wick);
        bars.push_back({open, high, low, close, 1.0, c.start + static_cast<std::int64_t>(i) * c.step});
        price = close;
    }
    return bars;
}

struct Outcome {
    std::string error;
    std::vector<std::uint64_t> folds;
    std::vector<Trade> trades;
    std::uint64_t final_hash = 0;
    pf_equity_stats_t stats{};
    std::vector<pf_equity_point_t> curve;
    double net_profit = 0.0;
    int loss_closes = 0;
};

Outcome observe(const RunCase& c, bool keep) {
    LedgerHost host(c, keep);
    const std::vector<Bar> bars = tape(c);
    const std::string input_tf = c.step == kDay ? "D" : std::to_string(c.step / kMinute);
    if (c.script_tf.empty() && !c.magnifier) {
        host.run(bars.data(), static_cast<int>(bars.size()));
    } else {
        host.run(bars.data(), static_cast<int>(bars.size()), input_tf,
                 c.script_tf.empty() ? input_tf : c.script_tf, c.magnifier, 4,
                 MagnifierDistribution::ENDPOINTS);
    }
    Outcome out;
    out.error = host.last_error();
    out.folds = host.folds;
    for (int i = 0; i < host.trade_count(); ++i) {
        out.trades.push_back(host.get_trade(i));
        if (out.trades.back().exit_comment == source::kIntradayLossComment) ++out.loss_closes;
    }
    out.final_hash = host.broker_state_hash();
    ReportC report{};
    host.fill_report(&report);
    out.stats = report.metrics.equity;
    out.curve.assign(report.equity_curve, report.equity_curve + report.equity_curve_len);
    out.net_profit = report.net_profit;
    BacktestEngine::free_report(&report);
    return out;
}

bool same_trade(const Trade& a, const Trade& b) {
    return a.entry_time == b.entry_time && a.exit_time == b.exit_time
        && std::memcmp(&a.entry_price, &b.entry_price, sizeof(double)) == 0
        && std::memcmp(&a.exit_price, &b.exit_price, sizeof(double)) == 0
        && std::memcmp(&a.qty, &b.qty, sizeof(double)) == 0
        && std::memcmp(&a.pnl, &b.pnl, sizeof(double)) == 0
        && a.entry_id == b.entry_id && a.exit_id == b.exit_id
        && a.exit_comment == b.exit_comment && a.is_long == b.is_long;
}

long long ledger_runs = 0;
long long ledger_folds = 0;
long long loss_closes = 0;

void day_ledger_runs() {
    const std::int64_t mar_2024 = 1709251200000LL;   // 2024-03-01 00:00 UTC
    const std::int64_t jan_2023 = 1672531200000LL;   // 2023-01-01 00:00 UTC
    std::vector<RunCase> cases;
    std::uint64_t seed = 11;
    for (const char* zone : {"", "UTC", "Etc/UTC", "America/New_York", "Asia/Tokyo"}) {
        for (Rule rule : {Rule::None, Rule::LossPercent, Rule::LossCash, Rule::LossDays,
                          Rule::Cap, Rule::All}) {
            cases.push_back({zone, rule, mar_2024, 15 * kMinute,
                             static_cast<int>(4 * 96 * 11 / kStride), "", false, ++seed});
            cases.push_back({zone, rule, jan_2023, kDay, static_cast<int>(730 / kStride), "",
                             false, ++seed});
        }
        for (bool magnifier : {false, true}) {
            cases.push_back({zone, Rule::All, mar_2024, 15 * kMinute,
                             static_cast<int>(4 * 96 * 12 / kStride), "60", magnifier, ++seed});
        }
    }
    for (const RunCase& c : cases) {
        const Outcome kept = observe(c, true);
        const Outcome computed = observe(c, false);
        ++ledger_runs;
        CHECK(kept.error.empty());
        CHECK(computed.error.empty());
        if (!kept.error.empty()) std::fprintf(stderr, "  run error: %s\n", kept.error.c_str());
        CHECK(kept.folds == computed.folds);
        CHECK(kept.final_hash == computed.final_hash);
        CHECK(kept.trades.size() == computed.trades.size());
        for (std::size_t i = 0; i < kept.trades.size() && i < computed.trades.size(); ++i)
            CHECK(same_trade(kept.trades[i], computed.trades[i]));
        CHECK(equity_stats_reference::first_difference(kept.stats, computed.stats) == nullptr);
        CHECK(kept.curve.size() == computed.curve.size());
        // The report's statistics are the plain walk over its own curve.
        const auto n = static_cast<std::int64_t>(kept.curve.size());
        const pf_equity_point_t* data = kept.curve.empty() ? nullptr : kept.curve.data();
        for (const char* tz : {c.zone.c_str(), "", "America/New_York"}) {
            const auto got = metrics::compute_equity_stats(data, n, 10000.0, tz, 400.0, 401.5,
                                                           n / 3, kept.net_profit);
            const auto want = equity_stats_reference::compute_equity_stats(
                data, n, 10000.0, tz, 400.0, 401.5, n / 3, kept.net_profit);
            CHECK(equity_stats_reference::first_difference(got, want) == nullptr);
        }
        ledger_folds += static_cast<long long>(kept.folds.size());
        loss_closes += kept.loss_closes;
    }
}

}  // namespace

int main() {
    day_ledger_runs();
    std::printf("test_chart_day_memo: %lld runs (%lld source folds, %lld intraday-loss closes) "
                "with the cache == without it\n",
                ledger_runs, ledger_folds, loss_closes);
    CHECK(ledger_runs == 70);
    CHECK(loss_closes > 0);
    if (failures == 0) {
        std::printf("test_chart_day_memo: ok (%lld checks)\n", checks);
        return 0;
    }
    for (const auto& [line, count] : failed_lines)
        std::fprintf(stderr, "  line %d failed %lld times\n", line, count);
    std::fprintf(stderr, "test_chart_day_memo: %d of %lld checks failed\n", failures, checks);
    return 1;
}
