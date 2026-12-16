// Reading a continuation, including from a strategy callback or between
// stream pushes, must leave the trader's account and report alone.
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <tuple>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;

int failures = 0;
int checks = 0;
#define CHECK(condition) do {                                                  \
    ++checks;                                                                  \
    if (!(condition)) {                                                        \
        std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #condition); \
        ++failures;                                                            \
    }                                                                          \
} while (0)

constexpr std::int64_t T = 1736121600000LL;
constexpr int kBars = 64;

bool at(const std::vector<int>& bars, int bar) {
    for (const int b : bars) if (b == bar) return true;
    return false;
}

std::vector<Bar> tape(int count, int from = 0) {
    std::vector<Bar> bars;
    for (int i = from; i < from + count; ++i) {
        const int phase = i % 8;
        const double p = 100.0 + 0.5 * (phase < 4 ? phase : 8 - phase) + 0.25 * (i % 3);
        bars.push_back({p, p + 0.5, p - 0.5, p + 0.25, 1.0,
                        T + static_cast<std::int64_t>(i) * 60000});
    }
    return bars;
}

struct Options {
    bool recording = false;
    bool coof = false;
};

auto trade_result(const Trade& t) {
    return std::make_tuple(t.entry_time, t.exit_time, t.entry_bar_index, t.exit_bar_index,
                           t.entry_id, t.exit_id, t.entry_comment, t.exit_comment,
                           t.is_long, t.qty, t.entry_price, t.exit_price, t.commission,
                           t.pnl, t.pnl_pct, t.max_runup, t.max_drawdown,
                           t.open_at_end, t.exit_from_bracket, t.close_cause);
}

class ViewStrategy final : public source::PineStrategyHost {
public:
    explicit ViewStrategy(const Options& options = {}) {
        set_syminfo_timezone("UTC+0");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.25);
        source::PineStrategyConfig config;
        config.initial_capital = 10000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 2.0;
        config.pyramiding = 2;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = 1.0;
        config.calc_on_order_fills = options.coof;
        configure_pine_strategy(config);
        set_broker_state_hash_recording(options.recording);
    }

    std::vector<int> read_latch_at;
    std::vector<int> read_live_at;
    int abort_at = -1;

    using Account = std::tuple<double, double, std::size_t, double, double>;
    Account account() const {
        const auto book = physical_position();
        return {book.signed_units, book.average_price, book.lot_count,
                net_profit(), open_profit(current_bar_.close)};
    }

    void on_source_bar(const Bar& bar) override {
        const int i = pine_bar_index();
        if (i % 8 == 1) strategy_entry("L", true);
        if (i % 8 == 2) strategy_exit("x", "L", bar.close + 1.0, bar.close - 1.0);
        if (i % 8 == 3) strategy_order("o", true, 1, bar.close - 2.0);
        if (i % 8 == 5) strategy_cancel("o");
        if (i % 16 == 6) strategy_entry("S", false, bar.close + 0.25);
        if (i % 16 == 12) strategy_close_all();
        if (at(read_live_at, i)) (void)native_continuation_hash();
        if (at(read_latch_at, i)) (void)broker_state_hash();
        balances.emplace_back(i, account());
        if (i == abort_at) request_abort();
    }

    void read_now() const {
        (void)broker_state_hash();
        (void)native_continuation_hash();
        (void)broker_state_hash();
    }

    auto result() const {
        std::vector<decltype(trade_result(Trade{}))> trades;
        for (int i = 0; i < report_trade_count(); ++i)
            trades.push_back(trade_result(get_report_trade(i)));
        return std::make_tuple(std::move(trades), account(), balances);
    }

private:
    std::vector<std::pair<int, Account>> balances;
};

void compare(const char* name, const ViewStrategy& plain, const ViewStrategy& reader) {
    const bool same = plain.last_error() == reader.last_error()
        && plain.last_run_status() == reader.last_run_status()
        && plain.result() == reader.result();
    if (!same) std::fprintf(stderr, "%s: reading the continuation changed the result\n", name);
    CHECK(same);
}

void script_reads(ViewStrategy& host) {
    host.read_live_at = {10, 30};
    host.read_latch_at = {20, 50};
}

void batch(const char* name, const Options& options, void (*drive)(ViewStrategy&)) {
    ViewStrategy plain(options), reader(options);
    script_reads(reader);
    drive(plain);
    drive(reader);
    CHECK(plain.last_error().empty());
    CHECK(plain.trade_count() > 0);
    reader.read_now();
    compare(name, plain, reader);
}

void chart(ViewStrategy& host) {
    const auto bars = tape(kBars);
    host.run(bars.data(), kBars);
}

void magnifier(ViewStrategy& host) {
    const auto bars = tape(kBars);
    host.run(bars.data(), kBars, "1", "1", true, 4, MagnifierDistribution::ENDPOINTS);
}

// Three inputs after the last complete bucket refresh the continuation.
void aggregated(bool with_magnifier) {
    ViewStrategy plain, reader;
    reader.read_live_at = {3};
    reader.read_latch_at = {8};
    const auto bars = tape(kBars - 1);
    for (auto* host : {&plain, &reader}) {
        host->run(bars.data(), kBars - 1, "1", "5", with_magnifier, 4,
                  MagnifierDistribution::ENDPOINTS);
        CHECK(host->last_error().empty());
    }
    reader.read_now();
    compare(with_magnifier ? "aggregated magnifier" : "aggregated", plain, reader);
}

void recording() {
    ViewStrategy plain, reader(Options{true, false});
    script_reads(reader);
    chart(plain);
    chart(reader);
    CHECK(plain.last_error().empty());
    reader.read_now();
    ReportC original{}, recorded{};
    plain.fill_report(&original);
    reader.fill_report(&recorded);
    CHECK(original.trades_len == recorded.trades_len);
    CHECK(original.net_profit == recorded.net_profit);
    BacktestEngine::free_report(&original);
    BacktestEngine::free_report(&recorded);
    compare("recording", plain, reader);
}

void stream(int abort_at) {
    ViewStrategy plain, reader;
    reader.read_live_at = {36, 45};
    reader.read_latch_at = {33, 40, 46};
    plain.abort_at = reader.abort_at = abort_at;
    const auto warmup = tape(30);
    CHECK(plain.stream_begin(warmup.data(), 30, "1"));
    CHECK(reader.stream_begin(warmup.data(), 30, "1"));
    const auto live = tape(34, 30);
    for (std::size_t i = 0; i < live.size(); ++i) {
        const bool pushed = plain.stream_push_bar(live[i]);
        CHECK(reader.stream_push_bar(live[i]) == pushed);
        if (!pushed) break;
        (void)reader.broker_state_hash();
        if (i % 3 == 0) (void)reader.native_continuation_hash();
    }
    if (abort_at < 0) {
        CHECK(plain.stream_end());
        CHECK(reader.stream_end());
    } else {
        CHECK(plain.native_state().failure.code == NativeFailureCode::Aborted);
        CHECK(reader.native_state().failure.code == NativeFailureCode::Aborted);
    }
    reader.read_now();
    compare("stream", plain, reader);
}

void aborted() {
    ViewStrategy plain, reader;
    script_reads(reader);
    plain.abort_at = reader.abort_at = 40;
    chart(plain);
    chart(reader);
    CHECK(plain.native_state().failure.code == NativeFailureCode::Aborted);
    CHECK(reader.native_state().failure.code == NativeFailureCode::Aborted);
    reader.read_now();
    compare("aborted", plain, reader);
}

// Leave the first batch unread, read the second, then reuse both hosts
// for a stream. Compare before the next begin replaces each result.
void reused() {
    ViewStrategy plain, reader;
    script_reads(reader);
    chart(plain);
    chart(reader);
    CHECK(plain.last_error().empty());
    compare("first batch", plain, reader);
    chart(plain);
    chart(reader);
    CHECK(plain.last_error().empty());
    reader.read_now();
    compare("second batch", plain, reader);
    reader.read_live_at.clear();
    reader.read_latch_at = {35};
    const auto warmup = tape(30);
    const auto live = tape(10, 30);
    for (auto* host : {&plain, &reader}) {
        CHECK(host->stream_begin(warmup.data(), 30, "1"));
        for (const auto& bar : live) CHECK(host->stream_push_bar(bar));
        CHECK(host->stream_end());
    }
    reader.read_now();
    compare("stream after batch", plain, reader);
}

void refused() {
    ViewStrategy plain, reader;
    chart(plain);
    chart(reader);
    CHECK(plain.last_error().empty());
    CHECK(reader.last_error().empty());
    const auto before = plain.result();
    auto repeated = tape(kBars);
    repeated[5].timestamp = repeated[4].timestamp;
    plain.run(repeated.data(), kBars);
    reader.run(repeated.data(), kBars);
    CHECK(!plain.last_error().empty());
    (void)reader.native_continuation_hash();
    reader.read_now();
    CHECK(plain.result() == before);
    compare("refused begin", plain, reader);
    script_reads(reader);
    chart(plain);
    chart(reader);
    CHECK(plain.last_error().empty());
    reader.read_now();
    compare("after refused begin", plain, reader);
}

} // namespace

int main() {
    batch("chart", {}, chart);
    batch("magnifier", {}, magnifier);
    aggregated(false);
    aggregated(true);
    batch("calculation after fills", {false, true}, chart);
    recording();
    stream(-1);
    stream(50);
    aborted();
    reused();
    refused();
    if (failures == 0)
        std::printf("test_adapter_continuation_view: %d checks, 0 failures\n", checks);
    return failures == 0 ? 0 : 1;
}
