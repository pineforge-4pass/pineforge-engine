// SPDX-License-Identifier: Apache-2.0
#include "order_reading.hpp"
#include <pineforge/exit_leg_lifecycle.hpp>
#include <orders/call.hpp>
#include <cmath>
#include <string>
#include <utility>

namespace {
using namespace pineforge::exit_legs;

bool apply_at(Lifecycle& state, Frame when, Operation operation) {
    const auto result = state.apply(state.target(),
                                    {state.target(), state.revision(), when, std::move(operation)});
    if (result == Result::Applied) return true;
    std::cerr << "NOT COMPARED event " << when.event << ": expected applied, actual "
              << static_cast<int>(result) << '\n';
    return false;
}

auto available(const Lifecycle& state) {
    return std::array{state.available(Leg::Stop, 4), state.available(Leg::Limit, 4),
                      state.available(Leg::Trail, 4)};
}

int peer_order(bool replace) {
    using namespace pineforge::order_machine;
    using pineforge::QuantityIntent;
    pine::orders::Desk book({1, 1}, [](const auto&, auto, auto) { return std::size_t{0}; });
    book.start();
    book.order({"first", "L"}, Side::Buy, 4);
    const auto first = book.jump(100);
    book.start();
    const auto stop = [&](const char* id, double share, double price) {
        book.exit({id, id}, {"L"}, QuantityIntent::fraction(share, 100), {{Price::Stop, price}});
    };
    if (replace) stop("X", 25, 95);
    stop("Y", 75, 90);
    if (replace) stop("X", 25, 90);
    book.order({"second", "L"}, Side::Buy, 8);
    const auto second = book.jump(100);
    book.start();
    if (!replace) stop("X", 25, 90);
    if (first.size() != 1 || second.size() != 1 || book.held() != 12) {
        std::cerr << "NOT COMPARED expected two openings and 12 units, got "
                  << first.size() + second.size() << " and " << book.held() << '\n';
        return 1;
    }
    const auto old = book.point(95);
    const auto fills = book.point(90);
    // Recorded on TradingView (PBX reading).
    // Repricing X puts Y first on the original lot. The new lot
    // receives X before Y only when the call already covered it.
    const std::string expected = replace ? "Y1:3 X1:1 X2:2 Y2:6 " : "Y1:3 Y2:6 X1:1 X2:2 ";
    std::string actual;
    for (const auto& fill : fills) {
        const auto owner = fill.owner == first.front().lot ? "1" :
                           fill.owner == second.front().lot ? "2" : "?";
        actual += fill.terms.key + owner + ":" + std::to_string(fill.steps) + " ";
    }
    if (old.empty() && actual == expected && book.held() == 0) return 0;
    std::cerr << "FAIL expected no fill at 95 then " << expected << "at 90; got "
              << old.size() << " at 95 then " << actual << "at 90\n";
    return 1;
}
} // namespace

int main() {
    using namespace order_reading;
    // Recorded on TradingView (PBX reading).
    // The stop, limit and trail each worked on a separate path.
    constexpr std::array staged{true, true, true};
    // Recorded on TradingView (PBX reading).
    // Both lots sold at the new stop, never at 95.
    constexpr std::array stops{90.0, 90.0};
    // Derived from rule 8 and rule 11 (machine play); no TradingView reading
    constexpr std::array cancelled{false, false};
    // Kept at the earlier value: no TradingView reading yet.
    constexpr std::array released{true, true, true, false, false, false};

    // Give the old and new definitions distinct stops.
    Lifecycle old;
    old.attach(10, 1);
    old.set_stop_price(95);
    Lifecycle fresh;
    fresh.attach(11, 1);
    fresh.set_stop_price(90);
    fresh.set_limit_price(120);
    fresh.set_trail_price(105);
    fresh.set_trail_offset(3);
    const Frame start{1, 4};
    const Frame requested{2, 4};
    const Frame end{3, 4, Domain::Ordinary, Phase::AfterMargin};
    const Barrier barrier{requested, {}, 0};
    const StageReplacement stage{{10, old.definition(10), barrier}};

    auto pending = fresh;
    if (!apply_at(pending, requested, stage)) return 1;
    int result = compare("staged without hold (stop, limit, trail)", staged, available(pending));

    auto copy = pending;
    copy.fork(12, 2);
    result |= compare("working stops on both lots", stops,
                      std::array{pending.prices().stop_price, copy.prices().stop_price});
    // Derived from rule 9, rule 11 and rule 16 (machine play); no TradingView reading
    constexpr std::array inherited{false, false, false};
    const auto& state = copy.suspension();
    const bool old_place = state && state->replacement && state->replacement->queue_predecessor == 10;
    result |= compare("new lot (pending release, old place, saved stop)", inherited,
                      std::array{copy.pending_replacement(), old_place, !std::isnan(copy.original_stop())});
    result |= compare("new lot (stop, limit, trail)", staged, available(copy));
    result |= peer_order(true);
    result |= peer_order(false);

    if (!apply_at(pending, end, CancelDeferredActivation{})) return 1;
    result |= compare("cancel (replacement, old stop)", cancelled,
                      std::array{pending.pending_replacement(), pending.original_stop() == 95});

    // Both releases start with the same suspended prices and retired
    // trail. This distinguishes waking the two prices from waking all.
    auto replacement = fresh;
    auto hold = fresh;
    const Suspend sleep{{Leg::Stop, Leg::Limit}, {}, ObservationWindow{start, 108, 105},
                        {Leg::Trail}};
    auto held = sleep;
    held.hold = barrier;
    if (!apply_at(replacement, start, sleep) || !apply_at(replacement, requested, stage) ||
        !apply_at(hold, requested, held) ||
        !apply_at(replacement, end, CompleteBarrier{end, replacement.release_barrier()}) ||
        !apply_at(hold, end, CompleteBarrier{end, hold.release_barrier()})) return 1;
    const auto r = available(replacement);
    const auto h = available(hold);
    // Derived from rule 12 (machine play); no TradingView reading
    // With the same start and claim, sleep alone cannot lower the best.
    constexpr std::array best{108.0, 108.0};
    result |= compare("prior best after release", best,
                      std::array{replacement.trail_best(), hold.trail_best()});
    auto one = fresh;
    if (!apply_at(one, start, sleep)) return 1;
    Prices stop_only;
    stop_only.stop_price = 90;
    one.set_prices(stop_only);
    if (!apply_at(one, requested, stage) ||
        !apply_at(one, end, CompleteBarrier{end, one.release_barrier()})) return 1;
    // Derived from rule 10 and rule 11 (machine play); no TradingView reading
    constexpr std::array only_stop{true, false, false};
    result |= compare("stop-only replacement", only_stop, available(one));
    return result | compare("release (stop, limit, trail for replacement then hold)", released,
                            std::array{r[0], r[1], r[2], h[0], h[1], h[2]});
}
