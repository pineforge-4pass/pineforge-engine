// SPDX-License-Identifier: Apache-2.0
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/detail/scratch_file.hpp>
#include <pineforge/detail/script_store.hpp>
#include <pineforge/map.hpp>

#include <algorithm>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr std::uint32_t total_kind = 32;
#ifdef PF_CACHE_KIND_TOTAL_MEMORY
static_assert(PF_CACHE_KIND_TOTAL_MEMORY == total_kind);
#endif

void require(bool ok, const std::string& why) {
    if (!ok) throw std::runtime_error(why);
}

class Example final : public source::PineStrategyHost {
public:
    Example() {
        source::PineStrategyConfig config;
        config.initial_capital = 1000000;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1;
        configure_pine_strategy(config);
        set_trace_enabled(true);
        set_broker_state_hash_recording(true);
    }
    pf_strategy_t handle() { return static_cast<BacktestEngine*>(this); }
    // `own`: the size that one store gets by its name beside the total.
    int set(std::uint64_t bytes, std::uint64_t own = 0, pf_cache_kind_t store = PF_CACHE_KIND_RECEIPT_TAIL_PAGES) {
        const pf_cache_policy_entry_v1 entries[] = {{total_kind, 0, bytes}, {store, 0, own}};
        const pf_cache_policy_v1 policy{sizeof(policy), 1, own ? 2u : 1u, entries, {}};
        return strategy_set_cache_policy_v1(handle(), &policy);
    }
    void on_source_bar(const Bar& bar) override {
        run_store = detail::ScratchRun::current();
        if (loops) return make_maps();
        strategy_entry(bar_index_ % 2 ? "right" : "left", bar_index_ % 2 == 0);
        trace("value", bar.close);
        if (reads_trades && trades_.size() > TradeLedger::kResidentRows) {
            trace("earliest", trades_.read(0).pnl);
            ledger_peak = std::max(ledger_peak, ledger_held());
        }
    }
    // What the ledger of closed trades keeps in memory above its fixed part.
    std::size_t ledger_held() const {
        const auto held = trades_.cache_resident_bytes();
        const auto fixed = TradeLedger::resident_cache_bytes(0);
        return held > fixed ? held - fixed : 0;
    }
    // A script whose loop makes a new map in every pass.
    void make_maps() {
        PineMap<int, double> map;
        for (int pass = 0; pass < 1000; ++pass) {
            map = PineMap<int, double>::new_();
            for (int key = 0; key < 20; ++key) map.put(key, pass + key);
            require(map.get(19) == pass + 19, "a new map lost a value");
        }
        script_pages = detail::map_current_store()->store->stats().pages_spilled;
    }
    bool loops = false, reads_trades = true;
    std::uint64_t script_pages = std::numeric_limits<std::uint64_t>::max();
    std::size_t ledger_peak = 0;
    std::shared_ptr<detail::ScratchRun> run_store;
};

class Result {
public:
    ReportC report{};
    Result(Example& engine, const std::vector<Bar>& bars) {
        engine.run(bars.data(), static_cast<int>(bars.size()));
        require(!engine.last_run_status() && engine.last_error().empty(),
                "NOT COMPARED run status=" + std::to_string(engine.last_run_status()) +
                "/0 error='" + engine.last_error() + "'/''");
        engine.fill_report(&report);
        require(!engine.last_run_status() && engine.last_error().empty(),
                "NOT COMPARED report status=" + std::to_string(engine.last_run_status()) +
                "/0 error='" + engine.last_error() + "'/''");
    }
    ~Result() { BacktestEngine::free_report(&report); }
    Result(const Result&) = delete;
};

// The stores a total is divided between: default size, then smallest size.
struct Share {
    detail::Store store;
    std::size_t usual, least = 0;
};

std::vector<Share> shares() {
    using S = detail::Store;
    using Memory = detail::StoreMemory;
    const CacheDefaults c{};
    const TradeCachePolicy t{};
    const CacheDefaults::NativeWindows n{};
    const CacheDefaults::LinkWindows l{};
    return {
        {S::ledger, c.ledger_cache_max_bytes},
        {S::roots, c.successor_root_pages.capacity_bytes},
        {S::receipts, c.receipt_tail_pages.capacity_bytes},
        {S::segments, c.chain_segment_pages.capacity_bytes},
        {S::equity, c.equity_curve_pages.capacity_bytes},
        {S::history, CacheDefaults::default_history_owner_bytes},
        {S::calendar, c.feed_calendar_pages.capacity_bytes},
        {S::recorded, c.recorded_series_pages.capacity_bytes},
        {S::orders, c.order_cache_bytes},
        {S::names, c.name_cache_bytes},
        {S::matches, c.match_cache_bytes},
        {S::output, c.output_cache_bytes},
        {S::lots, c.lot_cache_bytes},
        {S::materialized, c.materialized_cache_bytes},
        {S::fill, t.fill_bar_pages.capacity_bytes},
        {S::opening, t.opening_pages.capacity_bytes},
        {S::report, t.report_trade_pages.capacity_bytes},
        {S::events, n.event_cache_bytes, Memory::journal_minimum},
        {S::match, n.match_cache_bytes},
        {S::order, n.order_cache_bytes},
        {S::subscriptions, n.subscription_cache_bytes},
        {S::spans, n.calendar_cache_bytes},
        {S::diagnostics, n.diagnostic_cache_bytes},
        {S::feeds, n.feed_cache_bytes},
        {S::ticks, n.tick_chunk_bytes},
        {S::snapshots, n.snapshot_window_bytes},
        {S::points, n.output_chunk_bytes},
        {S::requests, n.request_window_bytes},
        {S::instruments, n.feed_window_bytes},
        {S::sites, n.site_window_bytes},
        {S::delivery, n.delivery_window_bytes},
        {S::days, n.calendar_window_bytes},
        {S::notes, l.note_window_bytes},
        {S::definitions, l.order_window_bytes},
        {S::settlement, l.settlement_window_bytes},
        {S::inputs, l.input_window_bytes},
        {S::rates, l.fx_window_bytes},
        {S::intent, l.intent_window_bytes},
        {S::partitions, l.partition_cache_bytes},
        {S::script, ScriptCachePolicy{}.resident_bytes, detail::script_store_minimum},
        {S::pages, CacheDefaults::default_spill_bytes, detail::ScratchRun::page_bytes + 32},
        {S::rows, Memory::row_shares * 64 * 1024},
    };
}

// Each store gets its smallest size and the same share of the rest, until it has
// its default. What a small store leaves goes to the others.
// expectation corrected: a share by default size -> equal shares, because beside the large
// order stores the series history got less than 1 percent of the total, and a script that
// reads a long window again on every bar went to the file each time.
void check_split(std::uint64_t floor) {
    using S = detail::Store;
    const auto stores = shares();
    require(stores.size() + 2 == detail::StoreMemory::count, // descriptors and journal are fixed
            "NOT COMPARED listed stores=" + std::to_string(stores.size()));
    std::uint64_t usual = 0;
    for (const auto& share : stores) usual += share.usual;
    constexpr std::uint64_t mib = 1024 * 1024;
    // floor + usual is the first total that covers every default.
    const std::uint64_t totals[] = {floor, 2 * floor, mib, 64 * mib, 256 * mib, floor + usual - 1,
                                    floor + usual, 1024 * mib, 8 * 1024 * mib, 64 * 1024 * mib};
    const std::vector<Bar> bar{{80, 81, 79, 80, 10, 1704067200000LL}};
    for (const auto total : totals) {
        Example engine;
        require(engine.set(total) == 0, "NOT COMPARED refused total=" + std::to_string(total));
        const Result result(engine, bar);
        require(engine.run_store && engine.run_store->memory(), "NOT COMPARED missing run limits");
        const auto& memory = *engine.run_store->memory();
        const auto journal = memory.limit(S::journal);
        auto given = memory.limit(S::descriptors) + journal;
        // The journal's fixed frames come out of the event store.
        const auto held = [&](const Share& share) {
            return memory.limit(share.store) + (share.store == S::events ? journal : 0);
        };
        std::uint64_t largest = 0; // of all shares
        for (const auto& share : stores) {
            given += memory.limit(share.store);
            largest = std::max<std::uint64_t>(largest, held(share) - share.least);
        }
        bool whole = true;
        for (const auto& share : stores) {
            const auto has = held(share), most = std::max(share.usual, share.least);
            whole &= has == most;
            // Shares of what does not divide evenly differ by one byte.
            require(share.least <= has && has <= most && (has == most || has - share.least + 1 >= largest),
                    "total=" + std::to_string(total) + " store=" +
                    std::to_string(static_cast<unsigned>(share.store)) + " limit=" +
                    std::to_string(has) + " largest share=" + std::to_string(largest) + " default=" +
                    std::to_string(share.usual));
        }
        // The total is given away, unless every store has its default.
        require(whole ? given <= total : given == total,
                "total=" + std::to_string(total) + " given=" + std::to_string(given));
        if (total == 64 * mib)
            require(memory.limit(S::history) == CacheDefaults::default_history_owner_bytes,
                    "history at 64 MiB=" + std::to_string(memory.limit(S::history)));
    }
}

// What a loop keeps in small maps fits into the script's share of a usual total, so not one
// page of the script's file is written.
void check_small_maps(std::uint64_t floor) {
    Example engine;
    engine.loops = true;
    constexpr std::uint64_t usual = 48 * 1024 * 1024; // what `auto` gives the stores above their least
    require(engine.set(floor + usual) == 0, "NOT COMPARED refused total for the maps");
    const std::vector<Bar> bar{{80, 81, 79, 80, 10, 1704067200000LL}};
    const Result result(engine, bar);
    require(engine.script_pages == 0, "a loop over small maps wrote " +
            std::to_string(engine.script_pages) + " pages of the script's file");
}

// The ledger's share of a total is the most that it may take, no size that it fills. So the rows of a report leave
// nothing in it when nobody else has read a trade, as in a run without a total. A size that the host names for the
// ledger is filled, beside a total too: there each of these rows stays.
void check_rows_of_a_report(const std::vector<Bar>& bars, std::uint64_t named) {
    Example engine;
    engine.reads_trades = false;
    engine.set_broker_state_hash_recording(false);
    require(engine.set(64 * 1024 * 1024, named, PF_CACHE_KIND_LEDGER_CACHE) == 0,
            "NOT COMPARED refused total for the rows of a report");
    const Result result(engine, bars);
    const auto rows = engine.closed_trade_count();
    require(rows > TradeLedger::kResidentRows, "NOT COMPARED trades=" + std::to_string(rows));
    // The writer of a report asks for them in this way, whole and one by one.
    for (std::size_t i = 0; i < rows; ++i)
        require(engine.get_report_trade(static_cast<int>(i)).exit_time == result.report.trades[i].exit_time,
                "another row " + std::to_string(i));
    const auto held = engine.ledger_held();
    require(named ? held >= rows * TradeLedger::kLedgerEntryBytes : held == 0,
            "the " + std::to_string(rows) + " rows of a report left " + std::to_string(held) +
            " bytes in the ledger's " + (named ? "own size" : "share"));
}

// Compare floating point fields as bytes (including NaNs), never structure
// padding, pointer addresses or the filename of a mapped array.
void compare(const ReportC& a, const ReportC& b, std::int64_t bars) {
    const auto aligned = [](const auto* x, const auto* y, std::int64_t n, std::int64_t m,
                            const char* name) {
        require(n == m && n >= 0 && (!n || (x && y)),
                std::string("NOT COMPARED ") + name + "=" + std::to_string(n) + "/" +
                std::to_string(m) + " present=" + std::to_string(x != nullptr) + "/" +
                std::to_string(y != nullptr));
    };
    aligned(a.trades, b.trades, a.trades_len, b.trades_len, "trades");
    aligned(a.trace, b.trace, a.trace_len, b.trace_len, "trace");
    aligned(a.trace_names, b.trace_names, a.trace_names_len, b.trace_names_len, "names");
    aligned(a.security_diag, b.security_diag, a.security_diag_len, b.security_diag_len, "diagnostics");
    aligned(a.equity_curve, b.equity_curve, a.equity_curve_len, b.equity_curve_len, "equity");
    require(a.broker_state_hash_len == bars && b.broker_state_hash_len == bars
            && a.broker_state_hash && b.broker_state_hash,
            "NOT COMPARED hashes=" + std::to_string(a.broker_state_hash_len) + "/" +
            std::to_string(b.broker_state_hash_len) + " expected " + std::to_string(bars));
#define SAME(field) require(std::memcmp(&a.field, &b.field, sizeof(a.field)) == 0, #field)
    SAME(total_trades); SAME(net_profit);
    SAME(input_bars_processed); SAME(script_bars_processed);
    SAME(security_feeds_total); SAME(security_eval_complete_total); SAME(security_eval_partial_total);
    SAME(magnifier_sub_bars_total); SAME(magnifier_sample_ticks_total);
    SAME(input_tf_seconds); SAME(script_tf_seconds); SAME(script_tf_ratio);
    SAME(needs_aggregation); SAME(bar_magnifier_enabled); SAME(metrics);
    require(a.trades_len > static_cast<int>(TradeLedger::kResidentRows) && a.equity_curve_len > 0
            && a.trace_len > 0 && a.trace_names_len > 0,
            "NOT COMPARED expected archived trades and nonempty arrays; trades=" +
            std::to_string(a.trades_len) + " curve=" + std::to_string(a.equity_curve_len) +
            " trace=" + std::to_string(a.trace_len) + " names=" + std::to_string(a.trace_names_len));
    for (std::int64_t i = 0; i < bars; ++i) SAME(broker_state_hash[i]);
    for (std::int64_t i = 0; i < a.equity_curve_len; ++i) SAME(equity_curve[i]);
    for (int i = 0; i < a.trace_len; ++i) SAME(trace[i]);
    for (int i = 0; i < a.trace_names_len; ++i)
        require(std::strcmp(a.trace_names[i], b.trace_names[i]) == 0, "trace name");
    for (int i = 0; i < a.security_diag_len; ++i) {
        SAME(security_diag[i].sec_id); SAME(security_diag[i].feed_count);
        SAME(security_diag[i].eval_complete_count); SAME(security_diag[i].eval_partial_count);
    }
    for (int i = 0; i < a.trades_len; ++i) {
        SAME(trades[i].entry_time); SAME(trades[i].exit_time);
        SAME(trades[i].entry_price); SAME(trades[i].exit_price);
        SAME(trades[i].pnl); SAME(trades[i].pnl_pct); SAME(trades[i].is_long);
        SAME(trades[i].max_runup); SAME(trades[i].max_drawdown);
        SAME(trades[i].qty); SAME(trades[i].commission);
        SAME(trades[i].entry_bar_index); SAME(trades[i].exit_bar_index);
        SAME(trades[i].open_at_end); SAME(trades[i].entry_commission);
    }
#undef SAME
}
} // namespace

int main() try {
    Example small;
    if (small.set(1024 * 1024) != 0)
        throw std::runtime_error(std::string("kind 32 rejected: ") +
                                 strategy_get_last_error_args(small.handle()));
    const auto minimum = [&] {
        const std::string prefix = "{\"input\":\"cache_policy\",\"minimum_bytes\":\"";
        const std::string args = strategy_get_last_error_args(small.handle());
        require(std::string(strategy_get_last_error_code(small.handle())) == "setting_rejected"
                && args.find(prefix) == 0 && args.find("\"reason\":\"value_below_minimum\"") !=
                    std::string::npos, "unexpected refusal: " + args);
        return std::stoull(args.substr(prefix.size()));
    };
    require(small.set(0) == -1, "zero total accepted");
    const auto floor = minimum();
    require(floor && small.set(floor - 1) == -1 && minimum() == floor, "incorrect minimum");
    require(small.set(floor) == 0, "advertised minimum rejected");
    require(small.set(floor, 8192) == -1 && minimum() == floor + 8192, "override not deducted");
    require(small.set(floor + 8192, 8192) == 0 &&
            small.cache_policy_config().receipt_tail_pages.capacity_bytes == 8192, "override resized");
    // A store with an entry of its own can be larger than its default.
    const auto larger = 2 * CacheDefaults{}.receipt_tail_pages.capacity_bytes;
    require(small.set(64 * 1024 * 1024, larger) == 0 &&
            small.cache_policy_config().receipt_tail_pages.capacity_bytes == larger, "larger override resized");
    check_split(floor);
    check_small_maps(floor);
    // expectation corrected: more than the default -> the default, because of the decision
    // for the release after 2.0.0: "A total limit never gives a store more than its default
    // size; who wants a larger store sets that store alone."
    require(small.set(std::numeric_limits<std::size_t>::max()) == 0 &&
            small.cache_policy_config().order_cache_bytes == CacheDefaults::default_order_pool_bytes,
            "large total expanded order storage");
    const auto total = 2 * floor;
    require(small.set(total) == 0, "small total rejected");
    // Enough that the rows of a small total can't hold a point for every bar.
    std::vector<Bar> bars;
    for (int i = 0; i < 768; ++i) {
        const auto p = 80.0 + (i % 17) * 0.25;
        bars.push_back({p, p + 1, p - 1, p + 0.125, 10, 1704067200000LL + i * 60000LL});
    }
    Result limited(small, bars);
#ifdef PF_CACHE_KIND_TOTAL_MEMORY
    require(small.run_store && small.run_store->memory(), "NOT COMPARED missing run counters");
    const auto& memory = *small.run_store->memory();
    std::cout << "peak=" << memory.peak() << " total=" << total
              << " written=" << memory.written() << " read=" << memory.read() << '\n';
    require(memory.written() > 0, "NOT COMPARED written=0 expected >0");
    require(memory.peak(detail::Store::pages) > 0, "NOT COMPARED shared pages=0 expected >0");
    require(small.ledger_peak > 0 && small.ledger_peak <= memory.peak(detail::Store::ledger),
            "NOT COMPARED ledger=" + std::to_string(small.ledger_peak) +
            " accounted=" + std::to_string(memory.peak(detail::Store::ledger)));
    const auto rows = memory.peak(detail::Store::rows);
    require(rows > 0 && rows < bars.size() * sizeof(pf_equity_point_t),
            "NOT COMPARED recorded rows=" + std::to_string(rows));
    require(memory.peak() > 0 && memory.peak() <= total, "invalid peak");
#else
    throw std::runtime_error("NOT COMPARED missing store accounting");
#endif
    Example normal;
    Result reference(normal, bars);
    compare(reference.report, limited.report, bars.size());
    check_rows_of_a_report(bars, 0);
    check_rows_of_a_report(bars, 2 * 1024 * 1024);
    return 0;
} catch (const std::exception& error) {
    std::cerr << "FAIL " << error.what() << '\n';
    return 1;
}
