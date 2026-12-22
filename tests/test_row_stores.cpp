#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/selected_window.h>

#include "../src/native_execution_consumer.hpp"
#include "../src/live_report.hpp"
#include "native_event_rows_fixture.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <vector>

namespace pineforge {
inline namespace engine_script_run_v23 {
int native_set_selected_window_v1(BacktestEngine*, const pf_selected_window_config_v1*) noexcept;
}
}

namespace {
using namespace pineforge;
namespace no = native_order;
using Consumer = NativeExecutionConsumer;
using Limit = std::optional<std::size_t>;
constexpr std::size_t small = 3 * sizeof(pf_equity_point_t);
constexpr std::int64_t first = 60000, step = 60000;
constexpr int count = 67;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

std::vector<Bar> tape(int n) {
    std::vector<Bar> bars;
    for (int i = 0; i < n; ++i) {
        const double p = 100 + i % 7;
        bars.push_back({p, p + 1, p - 1, p, 10, first + i * step});
    }
    return bars;
}

struct Prices final : NativeStrategyHost {
    int index = 0;
    bool own;
    Prices(Limit limit, bool record) : own(record) {
        NativeRunSpec spec;
        spec.identity = {"rows", 1};
        spec.input_tf = spec.script_tf = "1";
        spec.tickerid = spec.ticker = "sample";
        spec.timezone = "UTC";
        spec.session = "24x7";
        spec.price_tick = 1;
        spec.point_value = spec.account_fx = 1;
        spec.initial_capital = 10000;
        spec.report_policy = own ? NativeReportPolicy::HostRecorded : NativeReportPolicy::KernelRecorded;
        if (limit) Consumer::set_row_store_bytes(*this, *limit);
        require(configure_native(spec).status == NativeSetupStatus::Applied, "configuration");
        if (own) {
            const pf_selected_window_config_v1 window{sizeof window, 1, first, first + count * step};
            require(native_set_selected_window_v1(this, &window) == 0, "window");
        }
        declare_outputs(1, 1);
        require(set_outputs_enabled(true), "enable output");
        set_broker_state_hash_recording(true);
    }
    void on_native_run_begin() override { output_run_begin(); }
    void present_report(ReportC* report) const override {
        if (report->equity_curve_len)
            report->equity_curve[report->equity_curve_len - 1].equity += 0.25;
    }
    void on_native_bar(const Bar& bar, const NativeDecisionContext&) override {
        const auto i = index++;
        output_bar(bar.timestamp, bar.timestamp + 1);
        output_bar(bar.timestamp, bar.timestamp + step);
        output_value(0, bar.close);
        if (own) {
            store_equity_point({bar.timestamp, 10000.0 + i, 0});
            if (index == count) {
                auto point = recorded_equity_point(1);
                point.equity = 12345;
                replace_equity_point(1, point);
            }
        } else if (i % 6 == 0) {
            (void)submit({no::Transact{1}, "in", ""});
        } else if (i % 6 == 3) {
            (void)submit({no::Flatten{}, "out", ""});
        }
    }
};

struct Result {
    ReportC report{};
    std::array<std::int64_t, count> opens{}, ends{};
    std::array<double, count> values{};
    Result(const Result&) = delete;
    ~Result() { BacktestEngine::free_report(&report); }
    Result(Limit limit, bool own) {
        Prices host(limit, own);
        const auto bars = tape(count);
        host.run(bars.data(), count);
        require(!host.last_run_status() && host.index == count, "incomplete run");
        host.fill_report(&report);
        require(report.equity_curve && report.equity_curve_len == count + int(own),
                "equity length");
        require(own ? !report.broker_state_hash && !report.broker_state_hash_len
                    : report.broker_state_hash && report.broker_state_hash_len == count, "hash length");
        require(own ? report.equity_curve[2].equity == 12345 : report.trades_len > 0,
                "rewritten point or trades");
        const auto& stores = Consumer::bound(host).row_stores();
        if (limit) require(Consumer::bound(host).row_capacity_within_limit(host), "resident capacity");
        if (limit && *limit < count * sizeof(pf_equity_point_t)) {
            require(stores.equity.disk_rows() && (own || stores.hashes.disk_rows())
                    && stores.opens.disk_rows() && stores.ends.disk_rows(), "expected spill");
            require(internal::ReportArray<pf_equity_point_t>::window(report.equity_curve)
                    && (own || internal::ReportArray<std::uint64_t>::window(report.broker_state_hash)),
                    "expected mapped arrays");
        } else {
            require(!stores.equity.opened() && !stores.hashes.opened()
                    && !stores.opens.opened() && !stores.ends.opened()
                    && !internal::ReportArray<pf_equity_point_t>::window(report.equity_curve)
                    && !internal::ReportArray<std::uint64_t>::window(report.broker_state_hash),
                    "unexpected scratch");
        }
        std::int64_t written = 0;
        require(host.output_bars_len() == count &&
                host.output_bar_times_copy(0, opens.data(), ends.data(), count, &written)
                && written == count, "times");
        require(host.output_series_copy(0, 0, values.data(), count, &written)
                && written == count, "values");
        std::array<std::int64_t, 4> tail{};
        require(host.output_bar_times_copy(count - 4, nullptr, tail.data(), 4, &written)
                && written == 4 && std::equal(tail.begin(), tail.end(), ends.end() - 4),
                "partial time read");
    }
};

void live(Limit limit) {
    Prices host(limit, false);
    const auto bars = tape(count);
    require(host.stream_begin(bars.data(), 2, "1", "1"), "warmup");
    LiveReportAccumulator reader;
    for (int i = 1; i < count; ++i) {
        if (i > 1) require(host.stream_push_bar(bars[i]), "push");
        const auto patch = reader.update(host, i - 1);
        require(!reader.work().fallback_report_reads && !patch.equity.rows.empty()
                && !patch.hashes.rows.empty(), "live suffix");
        ReportC report{};
        host.fill_report(&report);
        const auto& points = patch.equity;
        const auto& hashes = patch.hashes;
        const bool same = report.equity_curve_len == i + 1 && report.broker_state_hash_len == i + 1
            && points.offset + points.rows.size() == static_cast<std::size_t>(i + 1)
            && hashes.offset + hashes.rows.size() == static_cast<std::size_t>(i + 1)
            && !std::memcmp(points.rows.data(), report.equity_curve + points.offset,
                            points.rows.size() * sizeof(pf_equity_point_t))
            && std::equal(hashes.rows.begin(), hashes.rows.end(), report.broker_state_hash + hashes.offset)
            && !std::memcmp(&patch.scalars.metrics.equity, &report.metrics.equity,
                            sizeof(report.metrics.equity));
        BacktestEngine::free_report(&report);
        require(same, "live and full equity");
    }
}

void compare(const Result& plain, Result& other) {
    const auto& a = plain.report;
    auto& b = other.report;
    require(a.equity_curve_len == b.equity_curve_len
            && a.broker_state_hash_len == b.broker_state_hash_len && a.trades_len == b.trades_len,
            "array lengths");
    require(!std::memcmp(a.equity_curve, b.equity_curve, a.equity_curve_len * sizeof(*a.equity_curve)),
            "equity bytes");
    if (a.broker_state_hash_len)
        require(!std::memcmp(a.broker_state_hash, b.broker_state_hash,
                             a.broker_state_hash_len * sizeof(*a.broker_state_hash)), "hash bytes");
    require(!std::memcmp(&a.metrics, &b.metrics, sizeof a.metrics)
            && a.total_trades == b.total_trades && a.net_profit == b.net_profit, "metrics");
    for (int i = 0; i < a.trades_len; ++i) {
        const auto& x = a.trades[i];
        const auto& y = b.trades[i];
        require(x.entry_time == y.entry_time && x.exit_time == y.exit_time
                && x.entry_price == y.entry_price && x.exit_price == y.exit_price
                && x.pnl == y.pnl && x.pnl_pct == y.pnl_pct && x.is_long == y.is_long
                && x.max_runup == y.max_runup && x.max_drawdown == y.max_drawdown
                && x.qty == y.qty && x.commission == y.commission
                && x.entry_bar_index == y.entry_bar_index && x.exit_bar_index == y.exit_bar_index
                && x.open_at_end == y.open_at_end && x.entry_commission == y.entry_commission,
                "trade fields");
    }
    require(plain.opens == other.opens && plain.ends == other.ends && plain.values == other.values,
            "output columns");
    b.equity_curve[0].equity = -1;
    if (a.broker_state_hash_len) {
        b.broker_state_hash[0] ^= 1;
        require(b.broker_state_hash[0] != a.broker_state_hash[0], "writable hashes");
    }
    require(b.equity_curve[0].equity == -1, "writable equity");
    BacktestEngine::free_report(&b);
    require(!b.equity_curve && !b.broker_state_hash, "array release");
}

struct Orders final : source::PineStrategyHost {
    int placed = 0;
    Orders(Limit limit, NativeEventRetention mode) {
        configure_pine_strategy({});
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        if (limit) Consumer::set_row_store_bytes(*this, *limit);
        if (mode == NativeEventRetention::Full) fixture_retain_all_events();
        else if (mode == NativeEventRetention::Commands)
            Consumer::bound(*this).set_retention_override(mode);
    }
    void on_source_bar(const Bar&) override {
        if (!placed) native_acknowledge_order_events(0);
        no::Request order;
        order.label = "direct";
        order.intent = no::Transact{1};
        order.trigger = no::Limit{40};
        const auto submitted = submit(order);
        require(submitted.handle.has_value(), "placement");
        strategy_order("placed" + std::to_string(placed++), true, 1, 50);
        require(cancel(*submitted.handle).status == no::CancelStatus::Cancelled, "cancellation");
    }
};

using Transcript = std::array<std::vector<std::uint64_t>, 3>;
Transcript record(Limit limit, NativeEventRetention mode) {
    Orders host(limit, mode);
    const auto bars = tape(200);
    require(host.stream_begin(bars.data(), 200, "1", "1") && host.placed == 200,
            "incomplete order run");
    const auto& consumer = Consumer::bound(host);
    const auto counts = consumer.placement_row_counts();
    require(counts.first == 200 && counts.second <= (limit ? *limit / 24 : 200),
            "placement history size");
    Transcript result;
    const auto orders = host.native_order_events(0);
    const auto journal = host.native_events(0);
    require(orders.size() == 600 && journal.size() >= orders.size(), "event counts");
    const auto fold = [&](const auto& rows, std::size_t index) {
        for (const auto& row : rows) {
            event_rows::Fold digest;
            event_rows::fold_row(digest, row);
            const auto request = [&](const no::Request& r) {
                digest.u(r.call_ordinal);
                digest.d(std::get<no::Transact>(r.intent).signed_units);
                const auto& price = std::get<no::Limit>(r.trigger);
                digest.d(price.price);
                digest.u(price.fill_through);
                digest.u(price.ignore_penetration);
                digest.u(r.fill_priority.open);
                digest.u(r.fill_priority.path);
                for (unsigned char c : r.comment) digest.u(c);
            };
            if (row.command) {
                if (const auto* a = std::get_if<no::AcceptedEvent>(&*row.command)) {
                    request(a->request());
                    digest.u(static_cast<std::uint64_t>(a->surface));
                } else {
                    const auto& c = std::get<no::CancelledEvent>(*row.command);
                    request(c.request());
                    digest.u(c.decision_bar_index);
                    digest.u(c.decision_time_ms);
                }
            }
            result[index].push_back(digest.h);
        }
    };
    fold(orders, 0);
    fold(journal, 1);
    fold(host.native_order_events(orders[298].ordinal), 2);
    require(result[2] == std::vector<std::uint64_t>(result[0].begin() + 299, result[0].end()),
            "receipt crossing cursor");
    return result;
}

// Without a limit too, no more of these rows stay in memory than events of the journal.
void bounded_without_limit() {
    constexpr int n = 2500;
    Orders host({}, NativeEventRetention::Window);
    const auto bars = tape(n);
    require(host.stream_begin(bars.data(), n, "1", "1") && host.placed == n,
            "incomplete long order run");
    const auto rows = Consumer::bound(host).placement_row_counts();
    require(rows.first == n && rows.second <= 2048, "placements kept in memory without a limit");
}
}

int main() try {
    for (bool own : {false, true}) {
        const Result plain({}, own);
        for (auto limit : {small, std::size_t{0}, (count + 1) * sizeof(pf_equity_point_t)}) {
            Result bounded(limit, own);
            compare(plain, bounded);
        }
    }
    live({});
    live(small);
    live(0);
    for (auto mode : {NativeEventRetention::Full, NativeEventRetention::Commands,
                      NativeEventRetention::Window}) {
        const auto plain = record({}, mode);
        for (auto limit : {small, std::size_t{0}})
            require(record(limit, mode) == plain, "order or journal readback");
    }
    bounded_without_limit();
    return 0;
} catch (const std::exception& error) {
    std::cerr << "FAIL: " << error.what() << '\n';
    return 1;
}
