#include "../src/native_execution_consumer.hpp"
#include <pineforge/native_host.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <tuple>

namespace pineforge {
inline namespace engine_script_run_v23 {
struct NativeExecutionConsumerProbe {
    static auto complete_target(NativeExecutionConsumer& c, const NativeStrategyHost& host,
                                const native_order::RequestHandle& handle) {
        c.cohort_opening_index_bytes_ = 0;
        return c.read_target(host, c.request_core().find_live(handle));
    }

    static bool holds_selection(const NativeExecutionConsumer& c) {
        return std::holds_alternative<native_order::SelectedExposure>(c.precommit_view_.scope);
    }

    static void check(const NativeExecutionConsumer& c, std::size_t bytes) {
        if (c.account_log_.capacity() > std::max<std::size_t>(1, bytes / sizeof(NativeAccountObservation)))
            throw std::runtime_error("resident account observations exceeded the event allowance");
        if (c.driver_log_.capacity() > std::max<std::size_t>(1, bytes / sizeof(NativeDriverPoint)))
            throw std::runtime_error("resident driver points exceeded the event allowance");
        if (c.applied_notifications_.size() > std::max<std::size_t>(
                1, bytes / sizeof(NativeExecutionConsumer::AppliedNotification)))
            throw std::runtime_error("resident notifications exceeded the event allowance");
        if (c.match_target_handles_.size() || c.drain_handles_.size() || c.drain_seeds_.size() > 1)
            throw std::runtime_error("the matcher retained an unbounded snapshot");
    }
};
}
}

namespace {
using namespace pineforge;
namespace no = pineforge::native_order;

void require(bool condition, const char* reason) {
    if (!condition) throw std::runtime_error(reason);
}

void set_windows(NativeStrategyHost& host, std::size_t bytes) {
    CacheDefaults::NativeWindows policy;
    policy.event_cache_bytes = bytes;
    policy.match_cache_bytes = bytes;
    policy.order_cache_bytes = bytes;
    policy.lot_cache_bytes = bytes;
    policy.calendar_cache_bytes = bytes;
    policy.subscription_cache_bytes = bytes;
    policy.diagnostic_cache_bytes = bytes;
    CacheDefaults{}.apply_native(host, policy);
}

void check_windows(const no::WorkingRequestCore& core, std::size_t bytes) {
    const auto peaks = core.native_window_stats();
    require(peaks.accounts.rows && peaks.drivers.rows && peaks.notifications.rows
            && peaks.named.rows && peaks.all.rows && peaks.journal.rows && peaks.fees.rows
            && peaks.series.rows && peaks.projection.rows && peaks.ranges.rows && peaks.warnings.rows,
            "missing event or cancellation measurements");
    for (const auto& peak : {peaks.accounts, peaks.drivers, peaks.notifications,
            peaks.drain, peaks.trails, peaks.seeds, peaks.due, peaks.starts, peaks.skipped,
            peaks.provenance, peaks.claims, peaks.named, peaks.all, peaks.targets,
            peaks.candidates, peaks.fees, peaks.pre_open, peaks.activation, peaks.series,
            peaks.feeds, peaks.projection, peaks.ranges, peaks.warnings}) {
        if (peak.rows)
            require(peak.width && peak.rows <= std::max<std::size_t>(1, bytes / peak.width),
                    "native scratch window exceeded its allowance");
    }
    require(peaks.journal.width && peaks.journal.rows <= std::max<std::size_t>(32, bytes / peaks.journal.width),
            "journal retained more than its chunk allowance");
    require(peaks.span_rows <= bytes / 4 / sizeof(std::pair<std::int64_t, std::int64_t>),
            "calendar span allowance exceeded");
    require(peaks.book_transfer <= bytes, "book transfer exceeded its allowance");
}

// Three rows fit exactly. Doubling the second allocation would retain a fourth.
struct TargetHost final : NativeStrategyHost {
    std::array<no::RequestHandle, 3> entries;
    no::CohortHandle cohort;
    int bars = 0;

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        if (++bars == 1) {
            cohort = cohort_open();
            for (auto& entry : entries) {
                entry = submit(no::Request{no::Transact{1}, "opening", ""}).handle.value();
                cohort_add(cohort, entry);
            }
        } else {
            no::Request exit{no::HostSized{no::HostSizedKind::Close, std::nullopt}, "exit", ""};
            exit.owner = no::BindCohort{cohort};
            exit.trigger = no::Limit{1000};
            const auto handle = submit(exit).handle.value();
            const auto target = NativeExecutionConsumerProbe::complete_target(
                as_native_consumer(execution_consumer()), *this, handle);
            require(target.openings.size() == entries.size(), "missing target observations");
            for (std::size_t i = 0; i < entries.size(); ++i)
                require(target.openings[i].queried_opening == entries[i]
                        && target.openings[i].has_live_matching_lot, "target membership changed");
            require(target.openings.capacity() <= entries.size(), "target exceeded the match allowance");
            require(cancel(handle).status == no::CancelStatus::Cancelled, "target cancellation failed");
            // A synchronous close needs a fixed selection, not a live roster.
            no::Request cut{no::Reduce{no::ExplicitUnits{3}}, "cut", ""};
            const auto cycle = target.openings.front().queried_cycle;
            cut.owner = no::BindOpenings{{entries[2], entries[0], entries[1]}, cycle, {}};
            const auto result = execute_current({submit(cut).handle.value()});
            const auto& applied = std::get<no::ExecutionAppliedEvent>(result);
            const auto& ids = std::get<no::SelectedExposure>(applied.scope).incarnations;
            require(applied.closed_units == 3 && ids.size() == entries.size(), "settlement lost openings");
            for (std::size_t i = 0; i < ids.size(); ++i)
                require(ids[i] == entries[i].incarnation, "settlement changed the opening order");
            require(!NativeExecutionConsumerProbe::holds_selection(as_native_consumer(execution_consumer())),
                    "precommit retained the selection after settlement");
        }
    }
};

void target_window() {
    TargetHost host;
    CacheDefaults::NativeWindows windows;
    windows.match_cache_bytes = host.entries.size() * sizeof(no::OpeningObservation);
    CacheDefaults{}.apply_native(host, windows);
    NativeRunSpec spec;
    spec.identity = {"complete reader", 1};
    spec.input_tf = spec.script_tf = "1";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.tickerid = "sample";
    spec.initial_capital = 10000;
    spec.point_value = spec.account_fx = 1;
    spec.price_tick = 0.01;
    require(host.configure_native(spec).status == NativeSetupStatus::Applied, "target setup refused");
    const Bar bars[] = {{100, 100, 100, 100, 1, 1736121600000LL},
                        {101, 102, 100, 101, 1, 1736121660000LL}};
    host.run(bars, 2);
    require(host.native_state().kind == NativeLifecycleKind::Completed, host.last_error().c_str());
    require(host.bars == 2, "target read was not reached");
}

struct Host final : NativeStrategyHost {
    std::size_t pairs = 0;
    std::size_t delivered = 0;
    int bar = 0;

    NativeExecutionConsumer& consumer() { return as_native_consumer(execution_consumer()); }

    void on_native_timeframe_bar(const Bar& bucket, const NativeTimeframeBarContext& context) override {
        const auto latest = native_series_bar(context.subscription);
        require(latest && latest->timestamp == bucket.timestamp && latest->close == bucket.close,
                "callback cannot read the projected bucket");
        ++delivered;
    }

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        if (bar++ == 0) {
            consumer().record_run_warning(1, "late", "{}");
            consumer().finish_run_warnings();
            const char* first = NativeExecutionConsumer::run_warnings_of(*this);
            consumer().record_live_run_warning(1, "late", "{\"ignored\":1}");
            consumer().record_live_run_warning(0, "a\"b", "{}");
            const char* next = NativeExecutionConsumer::run_warnings_of(*this);
            for (std::size_t i = 0; i < pairs; ++i)
                consumer().record_live_run_warning(static_cast<int>(i + 2), "more", "{}");
            require(std::strcmp(first, R"([{"args":{},"code":"late"}])") == 0
                    && std::strcmp(next, R"([{"args":{},"code":"a\"b"},{"args":{},"code":"late"}])") == 0,
                    "borrowed warnings changed after publication");
            for (std::size_t i = 0; i < pairs; ++i) {
                const auto id = std::to_string(i);
                require(submit(no::Request{no::Transact{1}, "open " + id, ""}).handle.has_value(),
                        "entry refused");
                require(submit(no::Request{no::Transact{-1}, "close " + id, ""}).handle.has_value(),
                        "exit refused");
                no::Request waiting{no::Transact{1}, "later " + id, "first"};
                waiting.trigger = no::Limit{10};
                require(submit(waiting).handle.has_value(), "first resting order refused");
                waiting.comment = "second";
                require(submit(waiting).handle.has_value(), "second resting order refused");
            }
        } else if (bar == 2) {
            require(cancel_where("first") == pairs, "named cancellation lost a request");
            require(cancel_all() == pairs, "bulk cancellation lost a request");
        }
    }
};

struct Workload {
    Host host;

    Workload(std::size_t pairs, std::size_t bytes) {
        host.pairs = pairs;
        set_windows(host, bytes);
        host.set_broker_state_hash_recording(true);
        NativeRunSpec spec;
        spec.identity = {"resident rows", 1};
        spec.input_tf = spec.script_tf = "1";
        spec.timezone = "UTC";
        spec.session = "24x7";
        spec.tickerid = "sample";
        spec.initial_capital = 10000;
        spec.point_value = spec.account_fx = 1;
        spec.fee_kind = NativeFeeKind::CashPerExecution;
        spec.fee_value = 0.01;
        spec.event_retention = NativeEventRetention::Full;
        spec.report_policy = NativeReportPolicy::KernelRecorded;
        NativeTimeframeSubscription series;
        series.tf = "2";
        series.lookahead = true;
        spec.subscriptions.assign(10, series);
        require(host.configure_native(spec).status == NativeSetupStatus::Applied, "setup refused");
        const std::array<Bar, 3> bars{{
            {100, 100, 100, 100, 1, 1736121600000LL},
            {101, 102, 100, 101, 1, 1736121660000LL},
            {102, 102, 102, 102, 1, 1736121720000LL}}};
        host.run(bars.data(), static_cast<int>(bars.size()));
        require(host.native_state().kind == NativeLifecycleKind::Completed, host.last_error().c_str());
        require(host.trade_count() == static_cast<int>(pairs), "wrong trade population");
    }
};

struct Run : Workload {
    ReportC report{};
    Run(std::size_t pairs, std::size_t bytes) : Workload(pairs, bytes) {
        NativeExecutionConsumerProbe::check(host.consumer(), bytes);
        check_windows(host.consumer().request_core(), bytes);
        host.fill_report(&report);
    }
    ~Run() { BacktestEngine::free_report(&report); }
};

auto trade_fields(const TradeC& t) {
    return std::tie(t.entry_time, t.exit_time, t.entry_price, t.exit_price, t.pnl,
                    t.pnl_pct, t.is_long, t.max_runup, t.max_drawdown, t.qty,
                    t.commission, t.entry_bar_index, t.exit_bar_index, t.open_at_end,
                    t.entry_commission);
}

void compare(Run& small, Run& large) {
    const auto& a = small.report;
    const auto& b = large.report;
    require(small.host.delivered && small.host.delivered == large.host.delivered,
            "projection deliveries differ");
    require(a.total_trades == b.total_trades && a.trades_len == b.trades_len
            && a.trades_len == small.host.trade_count() && a.net_profit == b.net_profit
            && a.input_bars_processed == b.input_bars_processed
            && a.script_bars_processed == b.script_bars_processed
            && a.security_diag_len == b.security_diag_len
            && a.security_feeds_total == b.security_feeds_total
            && a.security_eval_complete_total == b.security_eval_complete_total
            && a.security_eval_partial_total == b.security_eval_partial_total
            && a.broker_state_hash_len == 3 && a.broker_state_hash_len == b.broker_state_hash_len
            && a.equity_curve_len == b.equity_curve_len
            && std::memcmp(&a.metrics, &b.metrics, sizeof(a.metrics)) == 0,
            "report changed with the cache size");
    for (std::int64_t i = 0; i < a.equity_curve_len; ++i) {
        const auto& x = a.equity_curve[i];
        const auto& y = b.equity_curve[i];
        require(x.time_ms == y.time_ms && x.equity == y.equity && x.open_profit == y.open_profit,
                "equity curve changed");
    }
    for (int i = 0; i < a.security_diag_len; ++i) {
        const auto& x = a.security_diag[i];
        const auto& y = b.security_diag[i];
        require(x.sec_id == y.sec_id && x.feed_count == y.feed_count
                && x.eval_complete_count == y.eval_complete_count
                && x.eval_partial_count == y.eval_partial_count, "series diagnostics changed");
    }
    for (int i = 0; i < a.trades_len; ++i) {
        const auto x = small.host.get_trade(i);
        const auto y = large.host.get_trade(i);
        require(trade_fields(a.trades[i]) == trade_fields(b.trades[i])
                && x.entry_id == y.entry_id && x.exit_id == y.exit_id
                && x.entry_comment == y.entry_comment && x.exit_comment == y.exit_comment
                && x.entry_incarnation == y.entry_incarnation && x.close_cause == y.close_cause
                && x.cumulative_pnl == y.cumulative_pnl, "trade list changed");
    }
    for (std::int64_t i = 0; i < a.broker_state_hash_len; ++i)
        require(a.broker_state_hash[i] == b.broker_state_hash[i], "bar digest changed");
    require(small.host.native_continuation_hash() == large.host.native_continuation_hash(),
            "continuation changed");
    const auto left = small.host.native_events(0);
    const auto right = large.host.native_events(0);
    require(left.size() == right.size() && !left.empty(), "event count differs");
    std::size_t accounts = 0;
    for (std::size_t i = 0; i < left.size(); ++i) {
        const auto& x = left[i];
        const auto& y = right[i];
        require(x.kind == y.kind && x.ordinal == y.ordinal, "event order differs");
        if (x.account) {
            ++accounts;
            require(y.account && x.account->signed_units == y.account->signed_units
                    && x.account->marked_equity == y.account->marked_equity
                    && x.account->realized_balance == y.account->realized_balance,
                    "account replay differs");
        }
        if (x.driver)
            require(y.driver && x.driver->raw_price == y.driver->raw_price
                    && x.driver->coordinate.effective_time_ms == y.driver->coordinate.effective_time_ms,
                    "driver replay differs");
    }
    require(accounts == 2 * small.host.pairs, "not every fill reached the account history");
    const auto cursor = right[right.size() / 2].ordinal;
    const auto suffix = small.host.native_events(cursor);
    std::size_t seen = 0;
    for (const auto& row : right) {
        if (row.ordinal <= cursor) continue;
        require(seen < suffix.size() && suffix[seen].ordinal == row.ordinal
                && suffix[seen].kind == row.kind, "event cursor split a group");
        ++seen;
    }
    require(seen == suffix.size(), "extra suffix rows");
}
}

int main(int argc, char** argv) {
    // Measure one population in a fresh process, before the comparison
    // owns a second run and two complete event snapshots.
    if (argc == 3 && std::string(argv[1]) == "--measure") {
        const int pairs = std::stoi(argv[2]);
        require(pairs > 0, "expected a positive trade count");
        const Workload measured(static_cast<std::size_t>(pairs), 128);
        require(measured.host.delivered > 0, "no projected bars");
        return 0;
    }
    require(argc == 1, "unexpected arguments");
    target_window();
    for (const auto pairs : {4u, 12u, 36u}) {
        Run small(pairs, 128);
        Run large(pairs, 64 * 1024);
        compare(small, large);
    }
}
