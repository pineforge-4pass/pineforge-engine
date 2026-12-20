// A tenfold run may fill the remaining cache windows, but must not keep a list per bar.
// This counts live bytes requested through new; direct calls to malloc are invisible.
#define PINEFORGE_TEST_ALLOCATION_BYTES
#include "global_allocation_replacement.hpp"

#include <pineforge/pineforge.h>
#include <pineforge/cache_policy.hpp>
#include <pineforge/native_toolkit.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>
#include "../src/native_execution_consumer.hpp"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace pineforge;
namespace order = native_order;
namespace heap = global_allocation;

constexpr int warmup = 256;
constexpr int n = 4096;
constexpr int longest = 10 * n;
constexpr double capital = 1'000'000;
constexpr double fee = 0.25;

// Give the decoded ledger one order window so it spills even in the short run.
// Allow one full late allocation each for it, the two fill indexes and trade output.
constexpr auto ledger_bytes = CacheDefaults::default_order_bytes;
// Force the same small windows on both prefixes so the short run already
// fills them. The growth limit must not scale with the short-run defaults.
constexpr TradeCachePolicy pages{{ledger_bytes}, {ledger_bytes}, {ledger_bytes}};
constexpr auto allowance = ledger_bytes + pages.fill_bar_pages.capacity_bytes
    + pages.opening_pages.capacity_bytes + pages.report_trade_pages.capacity_bytes;
static_assert((longest - n) * 16 > 2 * allowance);

std::string entry_name(int i) { return "entry-" + std::to_string(i); }

Bar price_bar(int i) {
    const double p = 100 + i % 8;
    // The bar after the guarded entry reaches just one leg, alternating by cycle.
    const double high = p + (i % 16 == 6 ? 3 : 1);
    const double low = p - (i % 16 == 14 ? 4 : 1);
    return {p, high, low, p, 1, 1704067200000LL + i * 60000LL};
}

long resident_kib() {
    auto* status = std::fopen("/proc/self/status", "r");
    if (!status) return -1;
    char line[256];
    long kib = -1;
    while (std::fgets(line, sizeof line, status))
        if (std::sscanf(line, "VmRSS: %ld kB", &kib) == 1) break;
    std::fclose(status);
    return kib;
}

struct Native final : NativeStrategyHost {
    int calls = 0;
    order::RequestHandle stop, limit;
    order::CohortHandle group;

    Native() {
        NativeRunSpec spec;
        spec.identity = {"long-run", 1};
        spec.input_tf = spec.script_tf = "1";
        spec.tickerid = "TEST:LONG";
        spec.timezone = spec.chart_timezone = "UTC";
        spec.session = "24x7";
        spec.initial_capital = capital;
        spec.point_value = spec.account_fx = spec.price_tick = 1;
        spec.fee_kind = NativeFeeKind::CashPerUnit;
        spec.fee_value = fee;
        spec.report_policy = NativeReportPolicy::KernelRecorded;
        if (set_report_mode_v1(ReportMode::SUMMARY_ONLY) != PF_REPORT_MODE_ACCEPTED)
            throw std::runtime_error("native summary refused: " + last_error());
        if (configure_native(spec).status != NativeSetupStatus::Applied)
            throw std::runtime_error("native setup failed: " + last_error());
    }

    order::RequestHandle place(const order::Request& request) {
        const auto result = submit(request);
        if (result.status != order::SubmitStatus::Accepted || !result.handle)
            throw std::runtime_error("order not accepted: " + request.label);
        return *result.handle;
    }

    void quote(order::RequestHandle& handle, const order::Request& request) {
        if (!handle.incarnation) {
            handle = place(request);
            return;
        }
        order::ReplaceOptions options;
        options.keep_handle = true;
        const auto result = replace(handle, request, options);
        if (result.status != order::ReplaceStatus::Replaced || result.successor != handle)
            throw std::runtime_error("reprice lost handle: " + request.label);
    }

    void on_native_bar(const Bar& bar, const NativeDecisionContext&) override {
        const int i = calls++;
        if (!i) {
            group = cohort_open();
            NativeExecutionConsumer::bound(*this).record_live_run_warning(0, "wide_spread", "{}");
        }
        quote(stop, {order::Transact{1}, "stop", "", order::Stop{bar.close + 30}});
        quote(limit, {order::Transact{1}, "limit", "", order::Limit{bar.close - 30}});
        const auto id = place({order::Transact{1}, std::to_string(i), "", order::Limit{50}});
        // Membership survives cancellation. Never remove a member during this run.
        cohort_add(group, id);
        if (cancel(id).status != order::CancelStatus::Cancelled)
            throw std::runtime_error("cancel failed");

        switch (i % 8) {
        case 0: place({order::Transact{4}, entry_name(i), ""}); break;
        case 1: place({order::Reduce{order::ExplicitUnits{1}}, "trim", ""}); break;
        case 2: place({order::Transact{-5}, entry_name(i), ""}); break;
        case 3: place({order::Flatten{}, "flat", ""}); break;
        case 4: {
            native_toolkit::BracketSpec bracket;
            bracket.parent = place({order::Transact{2}, entry_name(i), ""});
            const order::Reduce all{order::OwnerOpenedUnits{}};
            bracket.take_profit = order::Request{all, "take", "", order::Limit{108}};
            bracket.stop_loss = order::Request{all, "loss", "", order::Stop{103}};
            const auto receipt = native_toolkit::submit_bracket(*this, bracket);
            if (!receipt.take_profit || !receipt.stop_loss)
                throw std::runtime_error("bracket incomplete");
            break;
        }
        }
    }

    bool workload_complete() const {
        const auto& core = NativeExecutionConsumer::bound(*this).request_core();
        // Count the members in place. Listing a group copies 24 bytes for each
        // one, and that copy would be measured as the run's peak.
        const auto members = core.cohort_origins(group).size();
        const char* warnings = NativeExecutionConsumer::run_warnings_of(*this);
        const bool warned = warnings && std::strstr(warnings, "wide_spread");
        if (members == static_cast<std::size_t>(calls) && warned && core.history_base()) return true;
        std::cerr << "NOT COMPARED: members " << members << '/' << calls << ", warning "
                  << warned << "/1, retired events " << core.history_base() << "/positive\n";
        return false;
    }
};

struct Script final : source::PineStrategyHost {
    int calls = 0, requested = 0, averages = 0;
    double last_requested = 0;
    ta::SMA average{8};

    Script() {
        source::PineStrategyConfig config;
        config.initial_capital = capital;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_CONTRACT);
        config.commission_value = fee;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
    }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "4", input_tf_, false);
    }

    void evaluate_security(int site, const Bar& bar, bool complete) override {
        if (site == 0 && complete) {
            last_requested = bar.close;
            ++requested;
        }
    }
    void clear_security(int) override {}

    void on_source_bar(const Bar& bar) override {
        const int i = calls++;
        if (std::isfinite(average.compute(bar.close))) ++averages;
        constexpr double missing = std::numeric_limits<double>::quiet_NaN();
        // Each standing order keeps its id as its price changes.
        strategy_order("stop", true, 1, missing, bar.close + 30);
        strategy_order("limit", true, 1, bar.close - 30);
        const auto id = std::to_string(i);
        strategy_order(id, true, 1, 150);
        strategy_cancel(id);
        int stops = 0, limits = 0, cancelled = 0;
        link_.standing_orders([&](const source::OrderLink::StandingOrder& row) {
            stops += row.id == "stop" && row.stop == bar.close + 30;
            limits += row.id == "limit" && row.limit == bar.close - 30;
            cancelled += row.id == id;
            return true;
        });
        if (stops != 1 || limits != 1 || cancelled)
            throw std::runtime_error("working stop/limit/cancelled counts "
                + std::to_string(stops) + "/" + std::to_string(limits) + "/"
                + std::to_string(cancelled) + ", expected 1/1/0");

        switch (i % 8) {
        case 0: strategy_entry(entry_name(i), true, missing, missing, 4); break;
        case 1: strategy_close(entry_name(i - 1), {}, 1); break;
        case 2: strategy_entry(entry_name(i), false, missing, missing, 2); break;
        case 3: strategy_close(entry_name(i - 1)); break;
        case 4:
            strategy_entry(entry_name(i), true, missing, missing, 2);
            strategy_exit("bracket", entry_name(i), 108, 103);
            break;
        }
    }

    bool workload_complete() const {
        if (requested == calls / 4 && last_requested == 107 && averages == calls - 7) return true;
        std::cerr << "NOT COMPARED: completed requests " << requested << '/' << calls / 4
                  << ", last close " << last_requested << "/107, averages "
                  << averages << '/' << calls - 7 << '\n';
        return false;
    }
};

// Market orders trade at the following open. The reversal sells three held
// units and opens two short; each unit pays once going in and once going out.
bool check_trades(const NativeStrategyHost& host, int bars, double equity) {
    const auto trades = host.closed_trade_count();
    if (trades != static_cast<std::size_t>(bars / 2)) {
        std::cerr << "NOT COMPARED: trades " << trades << '/' << bars / 2 << '\n';
        return false;
    }
    double balance = capital;
    std::size_t index = 0;
    struct Cut { int from, to; double entry, exit, signed_units; };
    for (int base = 0; base < bars; base += 8) {
        const Cut cuts[] = {{1, 2, 101, 102, 1}, {1, 3, 101, 103, 3},
                            {3, 4, 103, 104, -2}, {5, 6, 105, base % 16 ? 103.0 : 108.0, 2}};
        for (const auto& cut : cuts) {
            const auto row = host.closed_trade(index);
            const auto units = std::abs(cut.signed_units);
            const auto charge = 2 * units * fee;
            const auto profit = (cut.exit - cut.entry) * cut.signed_units - charge;
            if (row.entry_bar_index != base + cut.from || row.exit_bar_index != base + cut.to
                || row.entry_price != cut.entry || row.exit_price != cut.exit
                || row.is_long != (cut.signed_units > 0) || row.qty != units
                || row.commission != charge || row.pnl != profit) {
                std::cerr << "FAIL trade " << index << ": bars " << row.entry_bar_index << ','
                          << row.exit_bar_index << " prices " << row.entry_price << ',' << row.exit_price
                          << " units " << (row.is_long ? row.qty : -row.qty) << " fee "
                          << row.commission << " profit " << row.pnl << "; expected bars "
                          << base + cut.from << ',' << base + cut.to << " prices " << cut.entry
                          << ',' << cut.exit << " units " << cut.signed_units << " fee "
                          << charge << " profit " << profit << '\n';
                return false;
            }
            balance += profit;
            ++index;
        }
    }
    const auto remaining = host.physical_position().signed_units;
    if (remaining == 0 && equity == balance) return true;
    std::cerr << "FAIL: final units " << remaining << "/0, equity " << equity << '/' << balance << '\n';
    return false;
}

template<class Host>
bool measure(const Bar* tape, int count, std::size_t& peak) {
    heap::peak_bytes = heap::live_bytes;
    Host host;
    CacheDefaults policy;
    policy.ledger_cache_max_bytes = ledger_bytes;
    policy.order_cache_bytes = policy.match_cache_bytes = ledger_bytes;
    policy.ta_history_pages = CacheCapacity{1024 * 1024};
    CacheDefaults::LinkWindows link;
    link.order_window_bytes = ledger_bytes;
    policy.apply_link(host, link);
    host.set_trade_cache_policy(pages);
    // Fold equity as bars arrive and read closed trades one at a time.
    // The script presenter needs owning arrays, so never request an array report.
    const auto mode = host.set_equity_report_mode(ReportMode::SUMMARY_ONLY);
    if (mode != PF_REPORT_MODE_ACCEPTED) {
        std::cerr << "NOT COMPARED: equity summary status " << mode << "/0: " << host.last_error() << '\n';
        return false;
    }
    const auto start = std::chrono::steady_clock::now();
    host.run(tape, count, "1", "1");
    const std::chrono::duration<double, std::milli> elapsed = std::chrono::steady_clock::now() - start;
    const auto completed = host.native_state().kind == NativeLifecycleKind::Completed;
    const auto summary = host.equity_report_mode() == ReportMode::SUMMARY_ONLY;
    if (!completed || host.last_run_status() || !host.last_error().empty()
        || host.calls != count || host.script_bars_processed() != count
        || !summary || host.equity_logical_point_count() != count) {
        std::cerr << "NOT COMPARED: completed " << completed << "/1, status "
                  << host.last_run_status() << "/0, callbacks " << host.calls << '/' << count
                  << ", bars " << host.script_bars_processed() << '/' << count << ", summary "
                  << summary << "/1, equity points " << host.equity_logical_point_count() << '/'
                  << count << ", error '" << host.last_error() << "'/''\n";
        return false;
    }
    const double equity = host.native_marked_equity(tape[count - 1].close);
    if (!host.workload_complete() || !check_trades(host, count, equity)) return false;
    peak = heap::peak_bytes;
    const auto rss = resident_kib();
    std::cout << "bars=" << count << " trades=" << host.closed_trade_count() << " equity=" << equity
              << " ms=" << elapsed.count()
              << " live_bytes=" << heap::live_bytes << " peak_bytes=" << peak << " VmRSS=";
    if (rss < 0) std::cout << "unavailable\n";
    else std::cout << rss << " KiB\n";
    return true;
}

template<class Host>
int compare() {
    // One caller-owned tape supplies all three prefixes. Record continuously so
    // a surviving block is still counted, even when a later run releases it.
    std::vector<Bar> tape;
    tape.reserve(longest);
    for (int i = 0; i < longest; ++i) tape.push_back(price_bar(i));
    heap::recording = true;
    std::size_t first, small, large;
    if (!measure<Host>(tape.data(), warmup, first) || !measure<Host>(tape.data(), n, small)
        || !measure<Host>(tape.data(), longest, large)) return 1;
    const auto growth = static_cast<std::int64_t>(large) - static_cast<std::int64_t>(small);
    const bool flat = growth < static_cast<std::int64_t>(allowance);
    std::cout << (flat ? "PASS" : "FAIL") << ": peak growth " << growth
              << " bytes, required < " << allowance << " bytes\n";
    return flat ? 0 : 1;
}
} // namespace

int main(int argc, char** argv) {
    std::cout << std::setprecision(17);
    std::cerr << std::setprecision(17);
    try {
        if (argc == 2 && std::string_view(argv[1]) == "native") return compare<Native>();
        if (argc == 2 && std::string_view(argv[1]) == "script") return compare<Script>();
        std::cerr << "usage: test_long_run_memory native|script\n";
    } catch (const std::exception& error) {
        std::cerr << "NOT COMPARED: run interrupted: " << error.what() << '\n';
    }
    return 1;
}
