// Compare the standing book with the requests made by the script.
// Count rows delivered by a bulk read, without timing the walk.
#include <pineforge/pending_order_mirror.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>
#include "global_allocation_replacement.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <new>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using Standing = source::OrderLink::StandingOrder;
constexpr double nan = std::numeric_limits<double>::quiet_NaN();
int failures = 0;

#define CHECK(condition) do { if (!(condition)) { ++failures; \
    std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
} } while (false)

struct Expected {
    std::string id, from_entry, comment;
    double units, limit, stop;
};

// Only the raw standing_orders walk splits a bracket into working prices (rule 11).
std::vector<Expected> working_legs(const std::vector<Expected>& requests) {
    std::vector<Expected> rows;
    rows.reserve(2 * requests.size());
    for (const auto& r : requests) {
        if (r.from_entry.empty() || std::isnan(r.units)) {
            rows.push_back(r);
            continue;
        }
        const auto& text = r.comment.empty() ? r.id : r.comment;
        if (!std::isnan(r.limit))
            rows.push_back({r.id, r.from_entry, text, r.units, r.limit, nan});
        if (!std::isnan(r.stop))
            rows.push_back({r.id, r.from_entry, text, r.units, nan, r.stop});
    }
    return rows;
}

bool same_double(double a, double b) {
    return (std::isnan(a) && std::isnan(b)) || a == b;
}

void check_row(const pf_pending_order_v1_t& got, const Expected& want) {
    CHECK(got.id == want.id);
    CHECK(got.from_entry == want.from_entry);
    CHECK(got.comment == want.comment);
    // expectation corrected: 0 -> a ticket, even for a cover waiting for its entry.
    CHECK(got.incarnation != 0 && got.created_seq == 0);
    CHECK(got.birth_bar == got.created_bar && got.birth_bar >= 0);
    CHECK(same_double(got.qty, want.units));
    CHECK(same_double(got.limit_price, want.limit));
    CHECK(same_double(got.stop_price, want.stop));
    CHECK(std::isnan(got.trail_points) && std::isnan(got.trail_price));
    CHECK(std::isnan(got.trail_offset));
    CHECK(std::isnan(got.profit_ticks) && std::isnan(got.loss_ticks));
}

void enumerate(source::PineStrategyHost& host, const std::vector<Expected>& expected,
               bool reverse = false) {
    std::size_t copied = 0;
    // Exercise the client facade and its usual repeated size() condition.
    for (int i = 0; i < host.observe_pending_count_v1(); ++i) {
        const int index = reverse ? static_cast<int>(expected.size()) - 1 - i : i;
        pf_pending_order_v1_t row{};
        CHECK(host.observe_pending_copy_v1(index, &row) == 0);
        if (index >= 0 && static_cast<std::size_t>(index) < expected.size())
            check_row(row, expected[static_cast<std::size_t>(index)]);
        else CHECK(false);
        ++copied;
    }
    CHECK(copied == expected.size());
}

void enumerate_levels(source::PineStrategyHost& host, const std::vector<Expected>& expected) {
    std::size_t copied = 0;
    for (int i = 0; i < host.observe_pending_count_v1(); ++i) {
        double stop = nan, limit = nan, trail = nan;
        CHECK(host.observe_pending_effective_levels(i, &stop, &limit, &trail) == 0);
        if (static_cast<std::size_t>(i) < expected.size()) {
            const auto& want = expected[static_cast<std::size_t>(i)];
            CHECK(same_double(stop, want.stop));
            CHECK(same_double(limit, want.limit));
            CHECK(std::isnan(trail));
        } else CHECK(false);
        ++copied;
    }
    CHECK(copied == expected.size());
}

// The link lends the strings until the next change to the book. Read
// each row once per pass, even when comparing from the end.
enum class Pass { Forward, Reverse, Levels };
std::uint64_t walk(const source::OrderLink& link, const std::vector<Expected>& expected,
                   Pass pass) {
    std::vector<Standing> seen;
    seen.reserve(expected.size());
    const int visits = link.standing_orders([&](const Standing& row) {
        seen.push_back(row);
        return true;
    });
    CHECK(visits == static_cast<int>(seen.size()));
    if (seen.size() != expected.size()) {
        std::fprintf(stderr, "NOT COMPARED standing orders: got %zu, expected %zu\n",
                     seen.size(), expected.size());
        ++failures;
        return seen.size();
    }
    for (std::size_t i = 0; i < seen.size(); ++i) {
        const auto index = pass == Pass::Reverse ? seen.size() - 1 - i : i;
        const auto& got = seen[index];
        const auto& want = expected[index];
        CHECK(same_double(got.limit, want.limit));
        CHECK(same_double(got.stop, want.stop));
        CHECK(std::isnan(got.activation));
        if (pass == Pass::Levels) continue;
        CHECK(got.id == want.id && got.from_entry == want.from_entry);
        CHECK(got.comment == want.comment && same_double(got.units, want.units));
        CHECK(std::isnan(got.trail_points) && std::isnan(got.trail_price));
        CHECK(std::isnan(got.trail_offset));
        CHECK(std::isnan(got.profit_ticks) && std::isnan(got.loss_ticks));
    }
    return seen.size();
}

class ScalingHost final : public source::PineStrategyHost {
public:
    explicit ScalingHost(int count) : count_(count) {
        source::PineStrategyConfig config;
        config.initial_capital = 10'000'000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.margin_long = config.margin_short = 0.0;
        configure_pine_strategy(config);
    }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            strategy_entry("held", true, nan, nan, static_cast<double>(count_));
            return;
        }
        if (pine_bar_index() != 1) return;
        // The parent holds count units. Each bracket reserves one unit:
        // count * 1 = count, so no bracket depends on over-reservation.
        // At price 100, stops below 50 and limits above 200 never execute.
        for (int i = 0; i < count_; ++i)
            strategy_exit("exit-" + std::to_string(i), "held",
                          200.0 + i, 50.0 - i / 1000.0, nan, nan, nan, nan,
                          "pending bracket", 1.0);
        std::vector<Expected> requests;
        requests.reserve(count_);
        for (int i = 0; i < count_; ++i) {
            // derived from the rule; the old value had no TradingView reading
            // 1, 12a. Round a sell stop down, counting tenths of a cent.
            const int cents = 5000 - (i + 9) / 10;
            requests.push_back({"exit-" + std::to_string(i), "held", "pending bracket",
                                1.0, 200.0 + i, cents * 0.01});
        }
        const auto expected = working_legs(requests);
        // expectation corrected: 2 * count_ -> count_, because each exit has one host row.
        CHECK(observe_pending_count_v1() == count_);
        calls = walk(link_, expected, Pass::Forward);
        std::printf("projected pending brackets=%d visits=%llu bound=%llu\n",
                    count_, static_cast<unsigned long long>(calls),
                    static_cast<unsigned long long>(4ULL * count_));
        CHECK(calls > 0);
        if (calls > 4ULL * static_cast<std::uint64_t>(count_))
            std::fputs("FAIL projected pending visits exceeded linear bound\n", stderr);
        CHECK(calls <= 4ULL * static_cast<std::uint64_t>(count_));
        if (failures != 0) return;
        CHECK(walk(link_, expected, Pass::Reverse) <= 4ULL * count_);
        CHECK(walk(link_, expected, Pass::Levels) <= 4ULL * count_);
        observed = true;
    }
    std::uint64_t calls = 0;
    bool observed = false;
private:
    int count_;
};

class MutationHost final : public source::PineStrategyHost {
public:
    MutationHost() {
        // Cancelling pending orders does not close the filled parent.
        source::PineStrategyConfig config;
        config.pyramiding = 2;
        configure_pine_strategy(config);
    }
    void check(const std::vector<Expected>& expected) {
        enumerate(*this, expected);
        enumerate(*this, expected, true);
        enumerate_levels(*this, expected);
        pf_pending_order_v1_t invalid{};
        CHECK(observe_pending_copy_v1(-1, &invalid) == -1);
        CHECK(observe_pending_copy_v1(static_cast<int>(expected.size()), &invalid) == -1);
        const auto hash = broker_state_hash_projection();
        enumerate(*this, expected);
        CHECK(broker_state_hash_projection() == hash);
        ++observations;
    }
    std::vector<Expected> orders, children;
    void check_book() {
        auto requests = orders;
        requests.insert(requests.end(), children.begin(), children.end());
        check(requests);
    }
    void on_source_bar(const Bar&) override {
        // A waiting absolute request already has units. Use a share for
        // the unresolved-to-attached transition: 1/16 of this parent is
        // exactly one unit on fill (rules :105, :116).
        constexpr double child_percent = 100.0 / 16.0;
        if (pine_bar_index() == 0) {
            strategy_entry("parent", true, 50.0, nan, 16.0);
            orders = {{"parent", "", "", 16, 50, nan}};
            children.clear();
            for (int i = 0; i < 8; ++i) {
                strategy_exit("child-" + std::to_string(i), "parent",
                              200.0 + i, 10.0 + i, nan, nan, nan, child_percent);
                children.push_back({"child-" + std::to_string(i), "parent", "", nan,
                                    200.0 + i, 10.0 + i});
            }
            check_book();
            strategy_exit("child-3", "parent", nan, 25.0, nan, nan, nan, child_percent);
            children[3].limit = nan;
            children[3].stop = 25;
            check_book();
            strategy_cancel("child-1");
            children.erase(children.begin() + 1);
            check_book();
            for (int i = 0; i < 80; ++i) {
                strategy_order("order-" + std::to_string(i), true, 1.0, 5.0);
                orders.push_back({"order-" + std::to_string(i), "", "", 1, 5, nan});
            }
            check_book(); // insertions move vector storage
        } else if (pine_bar_index() == 1) {
            orders.erase(orders.begin());
            // expectation corrected: 2 -> 1, because each attached child keeps both prices on one row.
            for (auto& child : children) {
                child.units = 1;
                child.comment = child.id;
            }
            check_book(); // the pending parent filled; its brackets materialized
            strategy_exit("child-3", "parent", 250.0, 20.0, nan, nan, nan, nan, "", 1.0);
            children[2].limit = 250;
            children[2].stop = 20;
            check_book();
            strategy_cancel_all();
            check({});
            CHECK(observe_pending_count_v1() == 0);
            strategy_entry("new-parent", true, 5.0, nan, 1.0);
            strategy_exit("new-child", "new-parent", 300.0, 1.0);
            check({{"new-parent", "", "", 1, 5, nan},
                   {"new-child", "new-parent", "", nan, 300, 1}});
        }
    }
    int observations = 0;
};

enum class Observer { Count, Copy, Levels, Probe, Resolved };

class AllocationFailureHost final : public source::PineStrategyHost {
public:
    AllocationFailureHost(Observer observer, std::size_t fault)
        : observer_(observer), fault_(fault) {
        source::PineStrategyConfig config;
        config.initial_capital = 10'000'000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.margin_long = config.margin_short = 0.0;
        configure_pine_strategy(config);
    }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            strategy_entry("held", true, nan, nan, 3.0);
            return;
        }
        if (pine_bar_index() != 1) return;
        // Three one-unit brackets exhaust the three-unit parent. The buy at
        // 1 stays pending; the final bar reaches every limit, but no stop.
        for (int i = 0; i < 3; ++i)
            strategy_exit("exit-" + std::to_string(i), "held",
                          200.0 + i, 50.0 - i, nan, nan, nan, nan, "", 1.0);
        strategy_order("resting", true, 2.0, 1.0);
        // expectation corrected: 7 -> 4, because the host shows one bid and three complete exits.
        const std::vector<Expected> expected{{"resting", "", "", 2, 1, nan},
                                             {"exit-0", "held", "exit-0", 1, 200, 50},
                                             {"exit-1", "held", "exit-1", 1, 201, 49},
                                             {"exit-2", "held", "exit-2", 1, 202, 48}};
        const auto working = working_legs(expected);
        std::set<std::string_view> requests;
        int opening = -1, index = 0;
        link_.standing_orders([&](const Standing& order) {
            requests.insert(order.id);
            if (order.id == "resting") {
                CHECK(order.buy && order.limit == 1.0 && order.units == 2.0);
                opening = index;
            }
            ++index;
            return true;
        });
        if (requests.size() != 4 || index != static_cast<int>(working.size()) || opening != 0) {
            std::fprintf(stderr, "NOT COMPARED pending allocation: requests %zu/4 rows %d/%zu "
                         "opening %d/0\n", requests.size(), index, working.size(), opening);
            ++failures;
            return;
        }
        const auto hash = broker_state_hash_projection();
        const auto before = global_allocation::allocations;
        const auto refused = global_allocation::refused;
        pf_pending_order_v1_t copied{};
        double stop = nan, limit = nan, trail = nan, qty = nan;
        int close_only = -1, partition = -1, result = -1;
        std::fprintf(stderr, "pending allocation observer=%d fault=%zu\n",
                     static_cast<int>(observer_), fault_);
        global_allocation::fail_after = fault_;
        // Only the buffered view allocates. Interrupt its construction,
        // then read the same book directly with allocations disabled.
        try {
            CHECK(source_pending_view().size() == expected.size());
        } catch (const std::bad_alloc&) {
            CHECK(fault_ != std::numeric_limits<std::size_t>::max());
        }
        global_allocation::fail_after = std::numeric_limits<std::size_t>::max();
        global_allocation::refusing = true;
        switch (observer_) {
        case Observer::Count: result = observe_pending_count_v1(); break;
        case Observer::Copy: result = observe_pending_copy_v1(1, &copied); break;
        case Observer::Levels:
            result = observe_pending_effective_levels(1, &stop, &limit, &trail); break;
        case Observer::Probe:
            result = observe_probe_fill_qty(opening, 100.0, &qty, &close_only, &partition); break;
        case Observer::Resolved: result = observe_pending_level_resolved(1); break;
        }
        global_allocation::refusing = false;
        allocations = global_allocation::allocations - before;
        const auto refusals = global_allocation::refused - refused;
        if (fault_ == std::numeric_limits<std::size_t>::max()) {
            CHECK(refusals == 0);
            CHECK(allocations > 0);
        } else {
            CHECK(refusals == 1);
            // Only the allocations preceding the fault succeeded.
            CHECK(allocations == fault_);
        }
        switch (observer_) {
        case Observer::Count: CHECK(result == static_cast<int>(expected.size())); break;
        case Observer::Copy: CHECK(result == 0); check_row(copied, expected[1]); break;
        case Observer::Levels:
            CHECK(result == 0);
            CHECK(same_double(stop, expected[1].stop));
            CHECK(same_double(limit, expected[1].limit));
            CHECK(std::isnan(trail));
            break;
        case Observer::Probe:
            CHECK(result == 0 && qty == 2.0 && close_only == 0);
            // Follows the interface: a supplied quantity or amount is partition 0; the old value had no TradingView reading.
            CHECK(partition == PF_FILL_QTY_PARTITION_EXPLICIT);
            break;
        case Observer::Resolved: CHECK(result == 1); break;
        }
        const auto retry = global_allocation::allocations;
        CHECK(observe_pending_count_v1() == static_cast<int>(expected.size()));
        CHECK(source_pending_view().size() == expected.size());
        if (refusals) CHECK(global_allocation::allocations > retry);
        CHECK(broker_state_hash_projection() == hash);
        enumerate(*this, expected);
        enumerate_levels(*this, expected);
        observed = true;
    }
    std::size_t allocations = 0;
    bool observed = false;
private:
    Observer observer_;
    std::size_t fault_;
};

void allocation_failure_fallback() {
    const Bar bars[] = {{100, 100, 100, 100, 1, 60'000},
                        {100, 100, 100, 100, 1, 120'000},
                        {100, 203, 99, 100, 1, 180'000}};
    const auto run = [&](AllocationFailureHost& host) {
        host.run(bars, 3, "1", "1");
        CHECK(host.last_error().empty());
        CHECK(host.observed);
        CHECK(host.closed_trade_count() == 3);
        for (std::size_t i = 0; i < host.closed_trade_count(); ++i) {
            const auto row = host.closed_trade(i);
            // One unit bought at 100 and sold at 200+i earns 100+i,
            // with zero fees and slippage: total profit is 100+101+102.
            CHECK(row.entry_price == 100.0 && row.qty == 1.0);
            CHECK(row.exit_price == 200.0 + i && row.pnl == 100.0 + i);
            CHECK(row.commission == 0.0);
        }
        return host.broker_state_hash_projection();
    };
    AllocationFailureHost healthy(Observer::Count, std::numeric_limits<std::size_t>::max());
    const auto hash = run(healthy);
    if (failures) return;
    // The healthy observer supplies the allocation census; every fault is
    // inside the real cache build, with no product hook or guessed limit.
    for (const auto observer : {Observer::Count, Observer::Copy, Observer::Levels,
                                Observer::Probe, Observer::Resolved})
        for (std::size_t fault = 0; fault < healthy.allocations; ++fault) {
            AllocationFailureHost host(observer, fault);
            CHECK(run(host) == hash);
            if (failures) return;
        }
}
} // namespace

int main(int argc, char** argv) {
    const std::string_view group = argc > 1 ? argv[1] : "";
    const bool observers = argc == 1 || group == "observers";
    const bool scaling = argc == 1 || group == "scaling";
    const bool lower = scaling || group == "scaling_through_2000";
    const bool upper = scaling || group == "scaling_from_2000";
    if (argc > 2 || !(observers || lower || upper)) return 2;
    if (observers) {
        allocation_failure_fallback();
        if (failures) return 1;
    }
    if (lower || upper) {
        const Bar bars[] = {{100, 100, 100, 100, 1, 60'000},
                            {100, 100, 100, 100, 1, 120'000}};
        std::uint64_t previous = 0;
        // Both groups run 2000: it ends one ratio and starts the next.
        // The full run still visits each count once, in increasing order.
        for (const int count : std::array<int, 4>{{500, 1000, 2000, 4000}}) {
            if ((!lower && count < 2000) || (!upper && count > 2000)) continue;
            ScalingHost host(count);
            host.run(bars, 2, "1", "1");
            CHECK(host.last_error().empty());
            if (failures != 0) return 1; // a failed bound stops larger workloads
            CHECK(host.observed);
            if (previous != 0) CHECK(host.calls * 10 <= previous * 22);
            previous = host.calls;
            if (failures != 0) return 1;
        }
    }
    if (observers) {
        MutationHost mutation;
        const Bar fills[] = {{100, 100, 100, 100, 1, 60'000},
                             {50, 50, 50, 50, 1, 120'000}};
        for (int run = 0; run < 2; ++run) {
            const int before = mutation.observations;
            mutation.run(fills, 2, "1", "1");
            CHECK(mutation.last_error().empty());
            CHECK(mutation.observations == before + 8);
        }
    }
    std::printf("projected pending scaling: %d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
