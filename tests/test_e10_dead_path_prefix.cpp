// R5 lane E10 item 2: the settlement context carries no path prefix.
//
// `execution::PhysicalExecutionContext::preceding_exit_path_prefix` was read
// in one place — the non-hook excursion fold of
// BacktestEngine::build_close_trade_with_costs — and written NOWHERE in the
// tree: not in src/, tests/, examples/, runner/, tools/, benchmarks/,
// tutorial/ or the source adapter. A `std::optional<bool>` nobody assigns is
// empty at every call, so the branch behind it never ran in any run this
// engine has ever performed. Lane E6 measured that and recorded it; this lane
// deletes the member and its reader.
//
// The witnesses, source-free so this TU also runs in the kernel-only profile:
//
//   1. the type witness. No translation unit can set a path prefix, because
//      the member does not exist. This is the whole proof of unreachability:
//      a writer anywhere would have failed to compile. (Fail-before: against
//      the header closure at 8a5273a9 the static_assert below fires.) The
//      surviving sibling is asserted to be unchanged, so the deletion cannot
//      have taken the wrong field.
//
// The priced close binds after the entry fills. The trade sees only
// the part of the path up to the exit.
#include <pineforge/native_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <type_traits>
#include <vector>

using namespace pineforge;
namespace no = pineforge::native_order;
namespace ex = pineforge::execution;

namespace {

int checks = 0;
int failures = 0;

#define CHECK(expr) do {                                                      \
    ++checks;                                                                 \
    if (!(expr)) {                                                            \
        ++failures;                                                           \
        std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #expr);            \
    }                                                                         \
} while (false)

// Witness 1 -- the type witness.
template <class T, class = void>
struct has_path_prefix : std::false_type {};
template <class T>
struct has_path_prefix<
    T, std::void_t<decltype(std::declval<T&>().preceding_exit_path_prefix)>>
    : std::true_type {};

static_assert(!has_path_prefix<ex::PhysicalExecutionContext>::value,
              "PhysicalExecutionContext still carries the dead "
              "preceding_exit_path_prefix member");
static_assert(
    std::is_same<decltype(ex::PhysicalExecutionContext{}.preceding_exit_trail_peak),
                 std::optional<double>>::value,
    "the surviving preceding_exit_trail_peak carry must be untouched");

constexpr std::int64_t T0 = 1736121600000LL;
constexpr double kQty = 2.0;

bool near(double a, double b, double tol = 1e-9) { return std::abs(a - b) <= tol; }

Bar mk(std::int64_t t, double o, double h, double l, double c) {
    return {o, h, l, c, 1.0, t};
}

NativeRunSpec spec(const char* key, NativeCloseExecution close_execution) {
    NativeRunSpec s;
    s.identity = {key, 1};
    s.input_tf = "1";
    s.script_tf = "1";
    s.tickerid = "TEST:E10";
    s.timezone = "UTC";
    s.session = "24x7";
    s.initial_capital = 100000.0;
    s.point_value = 1.0;
    s.account_fx = 1.0;
    s.price_tick = 0.01;
    s.fee_kind = NativeFeeKind::CashPerExecution;
    s.fee_value = 0.0;
    s.close_execution = close_execution;
    return s;
}

// Submit a long entry and a priced close in the same calculation.
struct PricedExitHost final : NativeStrategyHost {
    no::Trigger exit_trigger = no::Market{};
    int bars = 0;

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        const int index = bars++;
        if (index == 1) {
            (void)submit({no::Transact{kQty}, "enter", ""});
            (void)submit({no::Flatten{}, "exit", "", exit_trigger});
        }
    }
};

// bar 1 is flat, so the lot carries no excursion into bar 2; bar 2 is
// high-first with its high 8.00 above the lot and its low 10.00 below.
std::vector<Bar> tape() {
    return {
        mk(T0, 100.0, 100.0, 100.0, 100.0),
        mk(T0 + 60000, 100.0, 100.0, 100.0, 100.0),
        mk(T0 + 120000, 100.0, 108.0, 90.0, 95.0),
        mk(T0 + 180000, 95.0, 95.0, 95.0, 95.0),
    };
}

void run_case(const char* tag, no::Trigger trigger,
              NativeCloseExecution close_execution, int want_entry_bar,
              double want_exit, double want_favorable, double want_adverse) {
    PricedExitHost host;
    host.exit_trigger = trigger;
    CHECK(host.configure_native(spec(tag, close_execution)).status
          == NativeSetupStatus::Applied);
    host.run(tape().data(), 4);
    CHECK(host.last_error().empty());
    CHECK(host.trade_count() == 1);
    CHECK(host.native_open_lots(95.0).empty());
    if (host.trade_count() != 1) return;
    const auto& trade = host.get_trade(0);
    CHECK(trade.is_long && trade.qty == kQty);
    CHECK(trade.entry_bar_index == want_entry_bar);
    CHECK(near(trade.entry_price, 100.0));
    CHECK(near(trade.exit_price, want_exit));
    CHECK(near(trade.max_runup, want_favorable));
    CHECK(near(trade.max_drawdown, want_adverse));
}

}  // namespace

int main() {
    // Both lots see the high before the stop: 2 * 8 = 16 up, 2 * 2 = 4 down.
    run_case("later-bar-stop", no::Stop{98.0}, NativeCloseExecution::AfterCalculation,
             1, 98.0, 16.0, 4.0);
    run_case("same-bar-stop", no::Stop{98.0}, NativeCloseExecution::NextEligiblePoint,
             2, 98.0, 16.0, 4.0);

    // A trail that ends at the peak still books its peak-derived favorable excursion.
    // expectation corrected: exit 107.99 one tick behind the peak -> 108 at it, because
    // docs/pages/native-engine.md says "A trail with a distance of zero is legal: its stop
    // rides the best price".
    run_case("trail-exit", no::Trail{0.0, std::nullopt, std::nullopt},
             NativeCloseExecution::AfterCalculation, 1, 108.0, 16.0, 0.0);

    std::printf("test_e10_dead_path_prefix: %d passed, %d failed\n",
                checks - failures, failures);
    return failures ? 1 : 0;
}
