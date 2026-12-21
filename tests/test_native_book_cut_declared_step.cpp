// A reduction at or above what its scope holds closes exactly what is held,
// also on a declared quantity step. Lots of 0.1 and 0.2 on a step of 0.1: the
// cap comes before the units are counted, so 0.1 + 0.2 summed in binary64, that
// sum plus 1e-9, and 1e300 each close the three steps held, as a wish of 0.3
// does: the settlement is Applied, both lots close whole and the position is
// flat. Once for the whole book across two openings, once for one opening that
// holds both fills. tests/test_native_scoped_close.cpp case 13 checks the same
// wishes on a book without a declared step (whole 1e-8 units).
#include "../src/engine_internal.hpp"
#include "../src/native_execution_consumer.hpp"

#include <pineforge/native_host.hpp>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

using namespace pineforge;
namespace ex = pineforge::execution;

int checks = 0;
int failures = 0;
std::string scenario = "setup";

#define CHECK(condition) do {                                                    \
    ++checks;                                                                    \
    if (!(condition)) {                                                          \
        ++failures;                                                              \
        std::printf("FAIL [%s] line %d: %s\n", scenario.c_str(), __LINE__,      \
                    #condition);                                                 \
    }                                                                            \
} while (0)

constexpr double kPrice = 100.0;
constexpr double kStep = 0.1;
constexpr int kBars = 6;

bool same_bits(double a, double b) {
    std::uint64_t aa = 0, bb = 0;
    static_assert(sizeof(aa) == sizeof(a));
    std::memcpy(&aa, &a, sizeof(a));
    std::memcpy(&bb, &b, sizeof(b));
    return aa == bb;
}

NativeRunSpec spec_for(const char* key) {
    NativeRunSpec s;
    s.event_retention = NativeEventRetention::Full;
    s.identity = {key, 1};
    s.input_tf = "1";
    s.script_tf = "1";
    s.tickerid = "STEP:BOOK";
    s.timezone = "UTC";
    s.session = "24x7";
    s.initial_capital = 10'000'000.0;
    s.point_value = 1.0;
    s.account_fx = 1.0;
    s.price_tick = 0.01;
    s.fee_kind = NativeFeeKind::CashPerExecution;
    s.fee_value = 0.0;
    s.quantity_grid = kStep;
    return s;
}

std::vector<Bar> flat_bars() {
    std::vector<Bar> bars;
    for (int i = 0; i < kBars; ++i)
        bars.push_back(Bar{kPrice, kPrice, kPrice, kPrice, 10.0, 60'000LL * (i + 1)});
    return bars;
}

// Seeds two lots through the settlement's own opening path, then inspects and
// settles one Reduce of `wish` on the book or on the one opening.
class StepHost final : public NativeStrategyHost {
public:
    StepHost(double wish, bool one_opening) : wish_(wish), one_opening_(one_opening) {}

    void on_native_run_begin() override {
        const ex::PhysicalExecutionContext context{current_bar_.timestamp, bar_index_, {}};
        seeded = seed(0.1, 7, context) && seed(0.2, one_opening_ ? 7 : 8, context);
        if (!seeded) return;
        lots_before = pyramid_entries_.size();
        const ex::Fill fill{kPrice, "close", "", 9};
        const ex::Action action = order_action::Reduce{wish_};
        const ex::CloseScope scope = one_opening_
            ? ex::CloseScope{ex::OpeningExposure{7, position_cycle_seq_}}
            : ex::CloseScope{ex::Book{}};
        inspect = inspect_native_settlement_scoped(action, fill, scope);
        result = settle_native_execution_scoped_at(action, fill, context, scope);
        for (const auto& lot : pyramid_entries_) lots.push_back(lot.qty);
        for (const auto& trade : trades_) rows.push_back(trade.qty);
        position = position_qty_;
    }

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}

    bool seeded = false;
    std::size_t lots_before = 0;
    ex::SettlementInspection inspect;
    ex::Result result;
    std::vector<double> lots, rows;
    double position = -1.0;

private:
    bool seed(double units, std::uint64_t incarnation, const ex::PhysicalExecutionContext& ctx) {
        return settle_native_execution_at(order_action::Transact{units},
                   ex::Fill{kPrice, "open", "", incarnation}, ctx).status
               == ex::Status::Applied;
    }

    double wish_;
    bool one_opening_;
};

double close_held(double wish, bool one_opening) {
    StepHost host(wish, one_opening);
    CHECK(host.configure_native(spec_for("book-cut-declared-step")).status
          == NativeSetupStatus::Applied);
    const auto bars = flat_bars();
    host.run(bars.data(), static_cast<int>(bars.size()));
    std::printf("  wish %a %s: inspect status=%d closed=%a lots=%zu; settle status=%d "
                "closed=%a opened=%a trades=%zu; position=%a lots=%zu rows=%zu\n",
                wish, one_opening ? "one opening" : "book",
                static_cast<int>(host.inspect.status), host.inspect.closed_units,
                host.inspect.resulting_lot_count, static_cast<int>(host.result.status),
                host.result.closed_units, host.result.opened_units,
                host.result.closed_trade_count, host.position, host.lots.size(), host.rows.size());
    // Setup: both lots are booked on the step before the close.
    CHECK(host.seeded);
    CHECK(host.lots_before == 2);
    // The close is Applied, takes all three steps and leaves nothing.
    CHECK(host.inspect.status == ex::Status::Applied);
    CHECK(host.inspect.resulting_abs_units == 0 && host.inspect.resulting_lot_count == 0);
    CHECK(host.result.status == ex::Status::Applied);
    CHECK(same_bits(host.result.closed_units, host.inspect.closed_units));
    CHECK(host.result.opened_units == 0 && host.result.closed_trade_count == 2);
    CHECK(host.position == 0 && host.lots.empty() && host.rows.size() == 2);
    // Each lot closes whole: one step, then two.
    CHECK(host.rows == (std::vector<double>{0.1, 0.2}));
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
    return host.result.closed_units;
}

void wish_at_or_above_held_on_step() {
    for (const bool one_opening : {false, true}) {
        scenario = one_opening ? "one-opening" : "whole-book";
        // A wish of 0.3 is the ordinary path; the three wishes above it close the same.
        const double held = close_held(0.3, one_opening);
        const double summed = 0.1 + 0.2;
        for (const double wish : {summed, summed + 1e-9, 1e300})
            CHECK(same_bits(close_held(wish, one_opening), held));
    }
}

} // namespace

int main() {
    wish_at_or_above_held_on_step();
    std::printf("%s test_native_book_cut_declared_step: %d checks, %d failures\n",
                failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
