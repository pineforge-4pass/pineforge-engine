// SPDX-License-Identifier: Apache-2.0
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <iostream>
#include <limits>
#include <set>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using Adapter = source::PineExecutionAdapter;

template<class T, class = void>
constexpr bool ranks_ids = false;
template<class T>
constexpr bool ranks_ids<T, std::void_t<decltype(std::declval<const T&>().global_exit_child_ranks(
    std::declval<const std::vector<source::SourceId>&>()))>> = true;

// Read demangled definitions from the single production object. References,
// nested lambdas and similar names such as projected_pending_at do not count.
std::set<std::string> adapter_methods() {
    constexpr std::string_view prefix = " pineforge::source::PineExecutionAdapter::";
    std::set<std::string> methods;
    for (std::string line; std::getline(std::cin, line);) {
        const auto pos = line.find(prefix);
        if (pos == std::string::npos || pos == 0) continue;
        const char type = line[pos - 1];
        if (type != 'T' && type != 't' && type != 'W') continue;
        const auto first = pos + prefix.size();
        const auto end = line.find('(', first);
        if (end != std::string::npos) methods.insert(line.substr(first, end - first));
    }
    return methods;
}

bool check(bool ok, const char* what) {
    if (!ok) std::cerr << "FAIL " << what << '\n';
    return ok;
}

constexpr double absent = std::numeric_limits<double>::quiet_NaN();
constexpr double capital = 1000;

struct RestingEntry final : source::PineStrategyHost {
    explicit RestingEntry(bool cancel) : cancel(cancel) {
        source::PineStrategyConfig config;
        config.initial_capital = capital;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            strategy_entry("bid", true, 48, absent, 1);
            if (!cancel) strategy_exit("cover", "bid", 54, absent);
        }
        if (pine_bar_index() == 1) {
            pending = strategy_pending_orders_len(this);
            if (cancel) {
                strategy_cancel("bid");
            } else {
                const auto before = broker_state_hash();
                pf_pending_order_v1_t entry{}, cover{};
                observed = strategy_pending_order_get(this, 0, &entry, sizeof entry) == 0
                    && strategy_pending_order_get(this, 1, &cover, sizeof cover) == 0
                    && std::string_view(entry.id) == "bid" && entry.qty == 1 && entry.limit_price == 48
                    && std::string_view(cover.id) == "cover" && std::isnan(cover.qty)
                    && cover.limit_price == 54
                    && strategy_pending_order_level_resolved(this, -1) == -1
                    && strategy_pending_order_level_resolved(this, pending) == -1
                    && strategy_pending_order_level_resolved(this, 0) == 1
                    && strategy_pending_order_level_resolved(this, 1) == 0
                    && strategy_pending_orders_len(this) == pending && broker_state_hash() == before;
            }
        }
    }

    double equity() const { return current_equity(); }
    bool cancel;
    int pending = -1;
    bool observed = false;
};

bool resting_entry(bool cancel) {
    // The limit rests for one full bar. Only the last bar reaches it.
    const Bar bars[] = {{50, 51, 49, 50, 1, 60000},
                        {50, 51, 49, 50, 1, 120000},
                        {50, 51, 48, 50, 1, 180000}};
    RestingEntry host(cancel);
    host.run(bars, 3);
    const int expected = cancel ? 1 : 2;
    if (!host.last_error().empty() || host.pending != expected) {
        std::cerr << "NOT COMPARED resting entry: expected " << expected
                  << " rows and no error, got " << host.pending << " rows, error="
                  << host.last_error() << '\n';
        return false;
    }
    if (cancel)
        return check(strategy_pending_orders_len(&host) == 0 && host.live_position_size() == 0
                     && host.trade_count() == 0 && host.report_trade_count() == 0
                     && host.equity() == capital, "cancelled entry opened a lot or changed equity");
    return check(host.observed, "pending levels, units, count or hash")
        && check(host.live_position_size() == 1 && host.trade_count() == 0
                 && host.report_trade_count() == 1 && host.get_report_trade(0).entry_id == "bid"
                 && host.get_report_trade(0).entry_price == 48
                 && strategy_pending_orders_len(&host) == 1
                 && strategy_pending_order_level_resolved(&host, 0) == 1,
                 "reached entry opens its lot and gives the exit units");
}
} // namespace

int main() {
    const auto methods = adapter_methods();
    if (!std::cin.eof() || std::cin.bad() || !methods.count("project")) {
        std::cerr << "NOT COMPARED adapter object: expected complete input and project=1, got eof="
                  << std::cin.eof() << " bad=" << std::cin.bad()
                  << " project=" << methods.count("project") << '\n';
        return 2;
    }
    bool ok = check(!ranks_ids<Adapter> && !methods.count("global_exit_child_ranks"),
                    "adapter ranks arbitrary entry ids");
    ok &= check(!methods.count("projected_level_resolved"), "adapter resolves detached placements");
    ok &= check(!methods.count("checked_live_key") && !methods.count("live_source_value"),
                "adapter decides live identity from placements");
    ok &= check(!methods.count("require_cohort_ticket") && !methods.count("require_cohort"),
                "adapter reserves cohorts for queued openings");
    ok &= resting_entry(true);
    ok &= resting_entry(false);
    return ok ? 0 : 1;
}
