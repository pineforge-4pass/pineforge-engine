// SPDX-License-Identifier: Apache-2.0
// Which tick a level and a print have where levels stand on the price grid. A level that is a
// tick has that tick, however fine the tick is. With Directional a print counts as the next
// tick on the order's side. Every price expected here is the one that version 1.16.0 pays.
#include "native_current_fixture.hpp"

using namespace r4_test;

namespace {
struct Drawn {
    double open, high, low, close;
};

// Prices are drawn in ticks above 1024. Turned over, each lies as far on the other side of
// 1024 and each purchase is a sale.
struct Drawing {
    double tick;
    NativeGridRounding rounding;
    std::vector<Drawn> bars;

    double price(double ticks, int way) const { return 1024 + way * ticks * tick; }
};

struct Paid {
    int bar = 0;
    double price = 0;
};

using Order = std::function<no::Request(int way)>;

// `first` is sent at the close of bar 1, `second` at the close of bar 2. The last fill counts.
Paid paid(const Drawing& drawing, int way, const Order& first, const Order& second = nullptr) {
    Host host;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, first(way));
        if (h.calculations == 2 && second) put(h, second(way));
    };
    auto setup = spec("level-ticks");
    setup.price_tick = drawing.tick;
    setup.price_grid = NativePriceGrid::QuantizeFillsAndTriggers;
    setup.grid_rounding = drawing.rounding;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    std::vector<Bar> bars;
    for (const auto& d : drawing.bars) {
        const double one = drawing.price(d.high, way), other = drawing.price(d.low, way);
        bars.push_back({drawing.price(d.open, way), std::max(one, other), std::min(one, other),
                        drawing.price(d.close, way), 1, T + int64_t(bars.size()) * 60000});
    }
    host.run(bars.data(), int(bars.size()));
    completed(host);
    Paid last;
    for (const auto& fill : events<no::ExecutionAppliedEvent>(host))
        last = {fill.interval_index() + 1, fill.resolved_price};
    return last;
}

void check(const Drawing& drawing, int way, const Paid& got, int bar, double ticks) {
    CHECK(got.bar == bar);
    near(got.price, drawing.price(ticks, way));
}

Order at_price(no::OrderIntent intent, const std::function<no::Trigger(int)>& trigger) {
    return [=](int way) {
        no::Request order{intent, "order", ""};
        if (auto* open = std::get_if<no::Transact>(&order.intent)) open->signed_units *= way;
        order.trigger = trigger(way);
        return order;
    };
}

const std::vector<Drawn> through{{6, 6, 6, 6}, {5, 6, -5, -4}, {-4, -3, -8, -6}, {-6, 7, -6, 5}};
const std::vector<Drawn> between{{6.3, 6.3, 6.3, 6.3}, {4.6, 5.2, -4.7, -3.6}, {-3.6, -2.6, -7.7, -6.2},
                                 {-6.2, 6.8, -6.2, 4.3}};

void a_level_on_a_fine_tick() {
    const Drawing fine{1.0 / 512, NativeGridRounding::HalfUp, through};
    const auto limit = at_price(no::Transact{1}, [&](int way) { return no::Limit{fine.price(2, way)}; });
    const auto sale = at_price(no::Transact{-1}, [](int) { return no::Market{}; });
    const auto stop = at_price(no::Flatten{}, [&](int way) {
        return no::StopLimit{fine.price(2, way), fine.price(3, way)};
    });
    for (const int way : {1, -1}) {
        check(fine, way, paid(fine, way, limit), 2, 2);
        check(fine, way, paid(fine, way, sale, stop), 4, 2);
    }
}

void a_print_counts_on_the_order_s_side() {
    const Drawing whole{1, NativeGridRounding::Directional, between};
    // Just below 3 the price counts as 2 for this stop and as 3 for the limit behind it.
    const auto sale = at_price(no::Transact{-1}, [&](int way) {
        return no::StopLimit{whole.price(2, way), whole.price(3, way)};
    });
    // The opening of bar 3 at -3.6 counts as -3 for this stop, so it is met there.
    const auto opening = at_price(no::Transact{-1}, [](int) { return no::Market{}; });
    const auto close = at_price(no::Flatten{}, [&](int way) {
        return no::StopLimit{whole.price(-3, way), whole.price(-2, way)};
    });
    for (const int way : {1, -1}) {
        check(whole, way, paid(whole, way, sale), 2, 3);
        check(whole, way, paid(whole, way, opening, close), 3, -4);
    }
}

} // namespace

int main() {
    test("a level on a fine tick", a_level_on_a_fine_tick);
    test("a print counts on the order's side", a_print_counts_on_the_order_s_side);
    std::printf("test_native_level_ticks: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
