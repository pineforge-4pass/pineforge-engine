#include "l4c_native_route_guard.hpp"
#include "../src/source/order_link_run.hpp"
#define PineStrategyHost PineNativeHost
#define signed_position_size live_position_size
#include "oracle_fixture_config_shim.hpp"

#include <pineforge/compat/pine/exit_activation.hpp>
#include <pineforge/pending_order_mirror.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

using namespace pineforge;
using namespace pineforge::compat::pine;

namespace pineforge::source {
struct OrderLinkTest {
    static const auto& run(const OrderLink& link) { return *link.run_; }
};
}

namespace {
int checks = 0;
int failures = 0;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; std::fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); } } while (0)
constexpr double na = std::numeric_limits<double>::quiet_NaN();

void activation_bounds_contract() {
    ExitLegActivation activation;
    CHECK(!activation.bounds().has_value());
    CHECK(activation.stop_ready(1, 0));
    CHECK(activation.limit_ready(1, 0));
    activation.bind({7, 3, 5});
    CHECK(activation.bounds().has_value());
    CHECK(activation.bounds()->position_cycle == 7
          && activation.bounds()->stop_first_bar == 3
          && activation.bounds()->limit_first_bar == 5);
    CHECK(!activation.stop_ready(7, 2) && activation.stop_ready(7, 3)
          && activation.stop_ready(7, 6));
    CHECK(!activation.stop_ready(8, 6));
    CHECK(!activation.limit_ready(7, 4) && activation.limit_ready(7, 5)
          && activation.limit_ready(7, 8));
    CHECK(!activation.limit_ready(8, 8));
    activation.unbind();
    CHECK(!activation.bounds().has_value());
    CHECK(activation.stop_ready(99, 0));
    CHECK(activation.limit_ready(99, 0));
    CHECK(activation.stop_ready(1, 0) && activation.limit_ready(1, 0));
    bool rejected = false;
    try { activation.bind({0, 1, 1}); } catch (const std::invalid_argument&) { rejected = true; }
    CHECK(rejected);
    rejected = false;
    try { activation.bind({1, -1, 1}); } catch (const std::invalid_argument&) { rejected = true; }
    CHECK(rejected);
    rejected = false;
    try { activation.bind({1, 1, -1}); } catch (const std::invalid_argument&) { rejected = true; }
    CHECK(rejected);
}

class Route final : public pineforge::source::PineStrategyHost {
public:
    explicit Route(bool long_side) : long_side_(long_side) {
        initial_capital_ = 100000;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1;
        margin_long_ = margin_short_ = 0;
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("E", long_side_, na, na, 1);
        if (bar_index_ == 1) {
            strategy_exit("X", "E", na, long_side_ ? 95 : 105);
            pending = l4c_pending_orders();
        }
    }
    bool long_side_;
    std::vector<pineforge::source::L4cPendingOrder> pending;
};

void public_projection_contract() {
    for (const bool long_side : {false, true}) {
        Route route(long_side);
        const Bar bars[] = {{100,100,100,100,1,0}, {100,100,100,100,1,60000},
                            {100,106,94,100,1,120000}};
        route.run(bars, 3);
        CHECK(route.last_error().empty());
        CHECK(route.pending.size() == 1);
        if (route.pending.size() == 1) {
            const auto& pending = route.pending.front();
            CHECK(pending.id == "X");
            CHECK(pending.from_entry == "E");
            CHECK(!pending.leg_activation.bounds().has_value());
            CHECK(pending.stop_price == (long_side ? 95 : 105));
            CHECK(pending.type == pineforge::source::L4cOrderType::EXIT);
        }
        CHECK(route.trade_count() == 1);
        if (route.trade_count() == 1) CHECK(route.get_trade(0).exit_id == "X");
    }
}

const pineforge::source::L4cPendingOrder* find_exit(
        const std::vector<pineforge::source::L4cPendingOrder>& orders) {
    for (const auto& order : orders)
        if (order.id == "X") return &order;
    return nullptr;
}

// The mirror has no activation receipt. Match the working stop to the
// first lot's native opening, even after a partial close or a second add.
class BracketHost : public pineforge::source::PineStrategyHost {
protected:
    const auto& book() const { return source::OrderLinkTest::run(link_).machine; }

    const order_machine::Exit* first_exit() const {
        if (book().lots().empty()) return nullptr;
        for (const auto& exit : book().lots().front().exits)
            if (exit.terms.key == "X" && exit.scope.id == "A") return &exit;
        return nullptr;
    }

    void check_bound(std::int64_t cycle, int first_bar) const {
        const auto* x = first_exit();
        CHECK(x && x->number && !x->asleep && x->made > 0);
        const auto lots = native_open_lots(na);
        CHECK(x && !lots.empty() && lots.front().entry_label == "A"
              && source::OrderLinkTest::run(link_).openings.find(book().lots().front().number)
                     == lots.front().entry_incarnation);
        CHECK(!lots.empty() && lots.front().cycle == cycle && cycle > 0);
        CHECK(!lots.empty() && lots.front().entry_bar_index == first_bar);
        CHECK(x && x->work.size() == 2 && x->work[1].kind == order_machine::Price::Stop
              && x->work[1].place && x->work[1].steps == x->made && x->work[1].level == 90);
    }
};

class RetainedExit final : public BracketHost {
public:
    RetainedExit() {
        initial_capital_ = 100000;
        commission_value_ = 0;
        margin_long_ = margin_short_ = 0;
        pyramiding_ = 10;
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) {
            strategy_exit("X", "A", 120, 90);
            // With no A the call is nothing. Once A is pending the exit
            // waits for its opening, still without a lot (rules :105).
            CHECK(!find_exit(l4c_pending_orders()) && book().cover().empty());
            strategy_order("A", true, 1);
            strategy_exit("X", "A", 120, 90);
            const auto* x = find_exit(l4c_pending_orders());
            CHECK(x && !x->leg_activation.bounds());
            CHECK(book().cover().size() == 1 && book().cover().front().waiting && !first_exit());
        }
        if (bar_index_ == 1) {
            check_bound(position_cycle_seq(), bar_index_);
        }
    }
};

class BracketBook final : public BracketHost {
public:
    BracketBook() {
        initial_capital_ = 100000;
        commission_value_ = 0;
        margin_long_ = margin_short_ = 0;
        pyramiding_ = 10;
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_order("A", true, 1);
        if (bar_index_ == 1) {
            strategy_exit("X", "A", 120, 90);
            cycle_ = position_cycle_seq();
            check_bound(cycle_, 1);
            const auto* x = find_exit(l4c_pending_orders());
            CHECK(x && !x->pine_exit_activation.evidence());
            strategy_order("A", true, 1);
        }
        if (bar_index_ == 2) {
            CHECK(physical_position().signed_units == 2 && position_cycle_seq() == cycle_);
            strategy_close("A", "", 0.5);
        }
        if (bar_index_ == 3) {
            CHECK(physical_position().signed_units == 1.5 && position_cycle_seq() == cycle_);
            const auto* old = first_exit();
            CHECK(old && old->cover && old->number && old->work.size() == 2);
            const auto before = old ? old->cover : 0;
            const auto reservation = old ? old->number : 0;
            const auto stop = old && old->work.size() == 2 ? old->work[1].place : 0;
            CHECK(book().cover().size() == 1 && book().cover().front().number == before);
            strategy_exit("X", "A", 120, 90);
            // A new call replaces the one cover. Its identical stop keeps
            // the old lot reservation and queue place (rules :121-122).
            const auto* x = first_exit();
            CHECK(x && x->cover != before && book().cover().size() == 1
                  && book().cover().front().number == x->cover && x->number == reservation);
            CHECK(x && x->work.size() == 2 && x->work[1].place == stop);
            check_bound(cycle_, 1);
            strategy_cancel("X");
            CHECK(!first_exit() && book().cover().empty());
            strategy_exit("X", "A", 120, 90);
            x = first_exit();
            CHECK(x && x->number != reservation && x->work.size() == 2 && x->work[1].place != stop);
        }
    }
private:
    std::int64_t cycle_ = 0;
};

// Ported from tests/test_exit_leg_activation.cpp:309.
void native_values_and_connected_constraints() {
    ExitLegActivation activation;
    activation.bind({7, 3, 5});
    bool refused = false;
    try { activation.bind({0, 1, 1}); } catch (const std::invalid_argument&) { refused = true; }
    CHECK(refused && activation.bounds().has_value() && activation.bounds()->position_cycle == 7);
    const Bar bars[] = {{100,100,100,100,1,0}, {100,100,100,100,1,60000},
                        {100,100,100,100,1,120000}, {100,100,100,100,1,180000}};
    RetainedExit retained;
    retained.run(bars, 2);
    CHECK(retained.last_error().empty());
    BracketBook book;
    book.run(bars, 4);
    CHECK(book.last_error().empty());
}

// Ported from tests/test_exit_leg_activation.cpp:347.
void original_policy_evidence_survives_new_owner_side() {
    bool invalid = false;
    try { (void)PineExitActivationPolicy({1, 1, 0, 100, 110, na, std::nullopt}); }
    catch (const std::invalid_argument&) { invalid = true; }
    CHECK(invalid);
    PineExitActivationPolicy policy({1, 1, 1, 100, 110, na, std::nullopt});
    // expectation corrected: held -> ready, because the round collects
    // all reached stops, including a stop past its level (rules :150).
    CHECK(!policy.holds_stop() && !policy.holds_limit());
    CHECK(policy.evidence()->position_cycle == 1 && policy.evidence()->stop_level == 110);
    PineExitActivationPolicy recross({1, 1, 1, 110, na, 105,
        compat::pine::LimitContinuation{compat::pine::LimitContinuationCause::FirstHighRecross, 9}});
    CHECK(!recross.holds_limit());
    PineExitActivationPolicy later({1, 1, 1, 110, na, 105,
        compat::pine::LimitContinuation{compat::pine::LimitContinuationCause::LaterSameOpen, 9}});
    CHECK(!later.holds_limit());
}
} // namespace

int main() {
    activation_bounds_contract();
    public_projection_contract();
    native_values_and_connected_constraints();
    original_policy_evidence_survives_new_owner_side();
    std::printf("exit leg activation: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
