// A new id at the live limit must fail the run without changing the orders.
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../src/source/order_link_run.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace pineforge::source {
// The same read-only view of the working orders as in test_order_link.
struct OrderLinkTest {
    static const auto& orders(const OrderLink& link) {
        return link.run_->machine.orders();
    }
    static bool has_cover(const OrderLink& link) {
        return !link.run_->machine.cover().empty();
    }
};
} // namespace pineforge::source

namespace {
std::string entry_id(std::size_t index) {
    return "live-" + std::to_string(index);
}

double entry_price(std::size_t index) {
    return 1.0 + 0.25 * index; // Even the last buy limit lies below every low.
}

class LiveLimitHost : public pineforge::source::PineStrategyHost {
public:
    explicit LiveLimitHost(std::size_t limit) : limit_(limit) {
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = 1e12;
        config.margin_long = config.margin_short = 0.0;
        config.pyramiding = 5000;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.25);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        pf_scratch_tables_v1 descriptor{};
        descriptor.struct_size = static_cast<std::uint32_t>(sizeof descriptor);
        descriptor.version = 1;
        descriptor.backend = PF_SCRATCH_TABLE_BOUNDED_MEMORY;
        const int tables = strategy_set_scratch_tables_v1(handle(), &descriptor);
        const int cap = strategy_set_scratch_live_order_ids_limit_v1(handle(), limit_);
        if (tables != 0 || cap != 0)
            throw std::runtime_error("NOT COMPARED: expected setter statuses 0/0; scratch="
                                     + std::to_string(tables) + " limit=" + std::to_string(cap));
    }

    pf_strategy_t handle() { return static_cast<pineforge::BacktestEngine*>(this); }

    void on_source_bar(const pineforge::Bar&) override {
        const auto bar = static_cast<std::size_t>(pine_bar_index());
        if (bar == limit_) {
            setup_error = order_mismatch();
            if (!setup_error.empty()) return;
            attempted = true;
        }
        strategy_entry(entry_id(bar), true, entry_price(bar),
                       std::numeric_limits<double>::quiet_NaN(), 1.0);
    }

    std::string order_mismatch() const {
        const auto& orders = pineforge::source::OrderLinkTest::orders(link_);
        if (orders.size() != limit_)
            return "expected " + std::to_string(limit_) + " working orders, got "
                + std::to_string(orders.size());
        for (std::size_t i = 0; i < limit_; ++i) {
            const auto& order = orders[i];
            const auto price = order.working_price();
            if (order.terms.key != entry_id(i) || price.kind != pineforge::order_machine::Price::Limit
                || price.level != entry_price(i))
                return "expected " + entry_id(i) + " limit " + std::to_string(entry_price(i))
                    + ", got " + order.terms.key + " kind " + std::to_string(price.kind)
                    + " price " + std::to_string(price.level);
        }
        return {};
    }

    bool attempted = false;
    std::string setup_error;

private:
    const std::size_t limit_;
};

void exit_without_a_target_at_limit() {
    struct ExitHost final : LiveLimitHost {
        ExitHost() : LiveLimitHost(1) {}
        void on_source_bar(const pineforge::Bar& bar) override {
            if (pine_bar_index() == 0) {
                LiveLimitHost::on_source_bar(bar);
                return;
            }
            setup_error = order_mismatch();
            if (!setup_error.empty()) return;
            attempted = true;
            strategy_exit("X", "absent", 2100.0, std::numeric_limits<double>::quiet_NaN());
        }
        bool has_cover() const { return pineforge::source::OrderLinkTest::has_cover(link_); }
    } host;
    const pineforge::Bar bars[] = {
        {2000, 2001, 1999, 2000, 1000, 86'400'000},
        {2000, 2001, 1999, 2000, 1000, 86'460'000},
    };
    host.run(bars, 2, "1", "1");
    if (!host.attempted)
        throw std::runtime_error("NOT COMPARED: expected one exit attempt, got none: "
                                 + host.setup_error + host.last_error());
    if (!host.last_error().empty())
        throw std::runtime_error("the exit with no target failed: " + host.last_error());
    // Derived from rule 4, rule 5, rule 6, rule 9 and rule 13 (machine play); no TradingView reading
    if (host.has_cover() || !host.order_mismatch().empty())
        throw std::runtime_error("an unrelated exit must leave only the waiting entry: "
                                 + host.last_error() + host.order_mismatch());
}

void check_limit(std::size_t limit, const std::string& printed_limit) {
    LiveLimitHost host(limit);
    std::vector<pineforge::Bar> bars(limit + 1);
    for (std::size_t i = 0; i < bars.size(); ++i)
        bars[i] = {2000.0, 2001.0, 1999.0, 2000.0, 1000.0,
                   86'400'000LL + static_cast<std::int64_t>(i) * 60'000};
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");

    if (!host.setup_error.empty())
        throw std::runtime_error("NOT COMPARED: " + host.setup_error);
    if (!host.attempted)
        throw std::runtime_error("NOT COMPARED: expected one extra entry, got none; run error: "
                                 + host.last_error());

    const auto handle = host.handle();
    const int status = strategy_last_run_status(handle);
    const std::string text = strategy_get_last_error(handle);
    const std::string code = strategy_get_last_error_code(handle);
    const std::string args = strategy_get_last_error_args(handle);
    const std::string expected = "more than " + printed_limit
        + " order ids active at once (placed and not yet closed or cancelled); "
          "close or cancel orders sooner, or reuse ids";
    if (status != 1 || text != expected || code != "scratch_capacity_exceeded"
        || args != R"({"resource":"cohort_orders_live"})")
        throw std::runtime_error("BEHAVIOR: expected status 1 and live id refusal '" + expected
                                 + "'; got status " + std::to_string(status) + " " + code
                                 + " " + args + " '" + text + "'");
    const auto mismatch = host.order_mismatch();
    if (!mismatch.empty()) throw std::runtime_error("BEHAVIOR: after refusal, " + mismatch);
    const auto open = host.native_open_lots(bars.back().close).size();
    const auto closed = host.closed_trade_count();
    if (open != 0 || closed != 0)
        throw std::runtime_error("BEHAVIOR: expected no trades, got " + std::to_string(open)
                                 + " open and " + std::to_string(closed) + " closed");
}
} // namespace

int main() {
    try {
        exit_without_a_target_at_limit();
        check_limit(4097, "4,097");
        check_limit(2, "2");
        std::puts("new order id at the live limit: OK");
        return 0;
    } catch (const std::exception& error) {
        const std::string_view message = error.what();
        std::fprintf(stderr, "%s%s\n", message.find("NOT COMPARED:") == 0 ? "" : "FAIL: ", error.what());
        return 1;
    }
}
