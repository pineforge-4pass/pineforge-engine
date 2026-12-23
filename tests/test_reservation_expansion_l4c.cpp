#include "l4c_native_route_guard.hpp"
#define PineStrategyHost PineNativeHost
#define signed_position_size live_position_size
#include "oracle_fixture_config_shim.hpp"

#include <algorithm>
#include <cstdio>
#include <limits>
#include <utility>
#include <vector>

using namespace pineforge;

namespace {
int checks = 0;
int failures = 0;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; std::fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); } } while (0)

class PublicRoute final : public pineforge::source::PineStrategyHost {
public:
    PublicRoute() {
        process_orders_on_close_ = true;
        initial_capital_ = 100000;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1;
        pyramiding_ = 3;
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("E", true, nan(), nan(), 1);
        if (bar_index_ == 1) {
            strategy_entry("A", true, nan(), nan(), 1);
            strategy_exit("X", "", 110, nan(), nan(), nan(), nan(), 100, "global");
            rows = source_pending_view();
        }
    }
    static double nan() { return std::numeric_limits<double>::quiet_NaN(); }
    std::vector<pineforge::source::FixtureIntentRow> rows;
};

void public_projection_contract() {
    PublicRoute route;
    const Bar bars[] = {{100,100,100,100,1,0}, {100,100,100,100,1,60000},
                        {100,111,99,100,1,120000}};
    route.run(bars, 3);
    CHECK(route.last_error().empty());
    CHECK(!route.rows.empty());
    bool found = false;
    for (const auto& row : route.rows) {
        if (row.id != "X") continue;
        // Derived from the general path (no special case); no TradingView reading; probe P-LL-global-cover filed
        CHECK(row.type == pineforge::source::FixtureIntentKind::EXIT);
        CHECK(row.qty_percent == 100);
        CHECK(row.qty == 1);  // Derived from rule 10 (machine play); no TradingView reading
        CHECK(row.from_entry.empty());
        found = true;
    }
    CHECK(found);
    const auto pending_add = [](const auto& row) {
        return row.id == "A" && row.type == pineforge::source::FixtureIntentKind::MARKET;
    };
    CHECK(std::any_of(route.rows.begin(), route.rows.end(), pending_add));
    // The open instruction covers the new lot when the add fills.
    CHECK(route.trade_count() == 2 && route.live_position_size() == 0);
    for (int i = 0; i < route.trade_count(); ++i) {
        const auto trade = route.get_trade(i);
        CHECK(trade.exit_id == "X" && trade.qty == 1 && trade.exit_price == 110);
    }
}

class LotCover final : public pineforge::source::PineStrategyHost {
public:
    LotCover() { pyramiding_ = 3; }
    void on_source_bar(const Bar&) override {
        const double absent = std::numeric_limits<double>::quiet_NaN();
        if (bar_index_ == 0) strategy_entry("seed", true, absent, absent, 10);
        if (bar_index_ == 1) {
            strategy_exit("first", "seed", 130, absent, absent, absent, absent, absent, "", 4);
            strategy_entry("add", true, absent, absent, 2);
            strategy_exit("rest", "", 120, absent);
            CHECK(grants() == std::vector<double>{6});
        }
        if (bar_index_ != 2) return;
        // The earlier claim clips the original lot only. A new instruction
        // after cancellation sets its own limit separately on both lots.
        CHECK(live_position_size() == 12);
        CHECK(grants() == std::vector<double>({2, 6}));
        strategy_cancel("rest");
        CHECK(grants().empty());
        strategy_exit("rest", "", 120, absent, absent, absent, absent, absent, "", 3);
        CHECK(grants() == std::vector<double>({2, 3}));
    }
private:
    std::vector<double> grants() const {
        std::vector<double> result;
        for (const auto& row : l4c_pending_orders())
            if (row.id == "rest") result.push_back(row.qty);
        std::sort(result.begin(), result.end());
        return result;
    }
};

class WaitingAdd final : public pineforge::source::PineStrategyHost {
public:
    enum Change { CancelExit, Rearm, Repeat, CancelAdd, SameName };
    explicit WaitingAdd(Change change) : change_(change) { pyramiding_ = 3; }

    void on_source_bar(const Bar&) override {
        const double absent = std::numeric_limits<double>::quiet_NaN();
        if (bar_index_ == 0) strategy_entry("seed", true, absent, absent, 10);
        if (bar_index_ != 1) return;
        strategy_entry("add", true, absent, absent, 2);
        strategy_exit("X", "", 120, absent);
        CHECK(pending_order_count() == 2);
        if (change_ == CancelExit || change_ == Rearm) strategy_cancel("X");
        if (change_ == Rearm) strategy_exit("X", "", 125, absent);
        if (change_ == Repeat) strategy_exit("X", "", 120, absent);
        if (change_ == CancelAdd) strategy_cancel("add");
        if (change_ == SameName) strategy_order("X", true, 2, 80);
    }
private:
    Change change_;
};

void cover_at_add_fill(const Bar* bars) {
    using PriceAndUnits = std::pair<double, double>;
    const auto check = [&](WaitingAdd::Change change, double held, std::vector<PriceAndUnits> expected) {
        WaitingAdd host(change);
        host.run(bars, 3, "1", "1");
        CHECK(host.last_error().empty() && host.live_position_size() == held);
        std::vector<PriceAndUnits> actual;
        for (const auto& row : host.l4c_pending_orders()) {
            CHECK(row.id == "X");
            actual.emplace_back(row.limit_price, row.qty);
        }
        std::sort(actual.begin(), actual.end());
        CHECK(actual == expected);
    };
    // Rule 8: withdrawing the exit removes its future cover as well as the seed's order.
    check(WaitingAdd::CancelExit, 12, {});
    // Rule 9: the new limit covers both the open ten and the incoming two.
    check(WaitingAdd::Rearm, 12, {{125, 2}, {125, 10}});
    // Rules 9 and 10: repeating the call still gives just one grant per lot.
    check(WaitingAdd::Repeat, 12, {{120, 2}, {120, 10}});
    // Rule 8: withdrawing only the add leaves the seed protected.
    check(WaitingAdd::CancelAdd, 10, {{120, 10}});
    // Rule 5: the plain buy keeps its two units apart from the two lots' exits.
    check(WaitingAdd::SameName, 12, {{80, 2}, {120, 2}, {120, 10}});
}

class ReducedAdd final : public pineforge::source::PineStrategyHost {
public:
    ReducedAdd() { pyramiding_ = 3; }
    void on_source_bar(const Bar&) override {
        const double absent = std::numeric_limits<double>::quiet_NaN();
        if (bar_index_ == 0) strategy_entry("seed", true, absent, absent, 10);
        if (bar_index_ != 1) return;
        strategy_entry("add", true, 90, absent, 3, "", "G", 2);
        strategy_order("first", true, 1, 95, absent, "G", 2);
        strategy_exit("X", "", 120, absent);
    }
};

void reduced_add_gets_its_filled_units() {
    const Bar bars[] = {{100,100,100,100,1,0}, {100,100,100,100,1,60000},
                        {100,100,89,100,1,120000}};
    ReducedAdd host;
    host.run(bars, 3, "1", "1");
    CHECK(host.last_error().empty() && host.live_position_size() == 13);
    std::vector<double> grants;
    for (const auto& row : host.l4c_pending_orders()) {
        CHECK(row.id == "X");
        grants.push_back(row.qty);
    }
    std::sort(grants.begin(), grants.end());
    // Rules 9, 10 and 14: the buy at 95 takes one off the three at 90. Each fill gets its own exit.
    CHECK(grants == std::vector<double>({1, 2, 10}));
}

class CutThenAdd final : public pineforge::source::PineStrategyHost {
public:
    explicit CutThenAdd(int cut) : cut_(cut) { pyramiding_ = 3; }
    void on_source_bar(const Bar&) override {
        const double absent = std::numeric_limits<double>::quiet_NaN();
        if (bar_index_ == 0) {
            strategy_entry("first", true, absent, absent, cut_);
            strategy_entry("seed", true, absent, absent, 10);
        }
        if (bar_index_ != 1) return;
        strategy_exit("X", "", 120, absent, absent, absent, absent, absent, "", absent, "G");
        strategy_order("trim", false, cut_, 110, absent, "G", 2);
        strategy_entry("add", true, absent, 115, 2);
    }
private:
    int cut_;
};

void cover_after_group_cut() {
    const Bar bars[] = {{100,100,100,100,1,0}, {100,100,100,100,1,60000},
                        {100,115,100,115,1,120000}};
    const auto check = [&](int cut, const std::vector<double>& expected) {
        CutThenAdd host(cut);
        host.run(bars, 3, "1", "1");
        CHECK(host.last_error().empty() && host.trade_count() == 1 && host.live_position_size() == 12);
        std::vector<double> grants;
        for (const auto& row : host.l4c_pending_orders()) {
            CHECK(row.id == "X");
            grants.push_back(row.qty);
        }
        std::sort(grants.begin(), grants.end());
        CHECK(grants == expected);
    };
    // Rules 14 and 15: the sale closes the first lot and cuts the seed's ten to six.
    check(4, {2, 6});
    // Rules 9 and 14: even a cut to zero leaves the call covering the next two units.
    check(10, {2});
}

class ReopenedCover final : public pineforge::source::PineStrategyHost {
public:
    ReopenedCover() { pyramiding_ = 3; }
    void on_source_bar(const Bar&) override {
        const double absent = std::numeric_limits<double>::quiet_NaN();
        if (bar_index_ == 0) strategy_entry("seed", true, absent, absent, 10);
        if (bar_index_ == 1) {
            strategy_entry("add", true, absent, 110, 2);
            strategy_exit("X", "", 120, absent);
            strategy_close_all();
        }
        if (bar_index_ == 2) {
            CHECK(live_position_size() == 0 && pending_order_count() == 1);
            strategy_entry("fresh", true, absent, absent, 20);
        }
        if (bar_index_ == 3) strategy_exit("X", "", 125, absent);
    }
};

void new_cover_takes_the_resting_add() {
    const Bar bars[] = {{100,100,100,100,1,0}, {100,100,100,100,1,60000},
                        {100,100,100,100,1,120000}, {100,100,100,100,1,180000},
                        {100,110,100,110,1,240000}};
    ReopenedCover host;
    host.run(bars, 5, "1", "1");
    CHECK(host.last_error().empty() && host.live_position_size() == 22);
    std::vector<double> grants;
    for (const auto& row : host.l4c_pending_orders()) {
        CHECK(row.id == "X" && row.limit_price == 125);
        grants.push_back(row.qty);
    }
    std::sort(grants.begin(), grants.end());
    // Rules 9 and 15: flat ends the old cover. The resting add opens under the new one.
    CHECK(grants == std::vector<double>({2, 20}));
}

} // namespace

int main() {
    public_projection_contract();
    const Bar bars[] = {{100,100,100,100,1,0}, {100,100,100,100,1,60000},
                        {100,100,100,100,1,120000}};
    LotCover cover;
    cover.run(bars, 3, "1", "1");
    CHECK(cover.last_error().empty() && cover.pending_order_count() == 3);
    cover_at_add_fill(bars);
    reduced_add_gets_its_filled_units();
    cover_after_group_cut();
    new_cover_takes_the_resting_add();
    std::printf("reservation expansion: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
