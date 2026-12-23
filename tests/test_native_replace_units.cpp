// SPDX-License-Identifier: Apache-2.0
// How often a size is counted while a program sends its orders anew, instead of seconds.
//
// The program holds two units between a stop and a target and sends both anew at every
// calculation, for the same size at another price. The target names a little more than two
// units. What an order has was counted when it was accepted, so an order that keeps its
// size has nothing to count: no size, in a run of 100 bars as in one of 400. A call that
// spells the same count in another way is counted, and the order keeps the count it has.
//
// Only a library built with assertions counts the work.
#include <pineforge/order_machine.hpp>
#include "native_current_fixture.hpp"

#include <cstdint>
#include <utility>
#include <vector>

using namespace r4_test;

namespace {

// The sizes counted on this thread while it stands.
struct Watch {
    order_action::TradeWork work;
    order_action::TradeWork* before = std::exchange(order_action::TradeWork::active, &work);
    ~Watch() { order_action::TradeWork::active = before; }
};

no::Request at(no::Request request, no::Trigger trigger) {
    request.trigger = std::move(trigger);
    return request;
}

void send_anew(Host& h, no::RequestHandle& order, const no::Request& request) {
    const auto result = h.replace(order, request);
    REQUIRE(result.status == no::ReplaceStatus::Replaced && result.successor);
    order = *result.successor;
}

std::uint64_t counted_in(int bars) {
    constexpr double more = 2.000000004;
    Host host;
    no::RequestHandle stop, target;
    std::uint64_t counted = 0;
    int sent = 0;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(2));
        if (h.calculations == 2) {
            stop = put(h, at(reduce(2, "stop"), no::Stop{50}));
            target = put(h, at(reduce(more, "target"), no::Limit{200}));
        }
        if (h.calculations < 3) return;
        const double other = h.calculations % 2;
        const Watch watch;
        send_anew(h, stop, at(reduce(2, "stop"), no::Stop{50 + other}));
        send_anew(h, target, at(reduce(more, "target"), no::Limit{200 + other}));
        counted += watch.work.counts;
        sent += 2;
    };
    std::vector<Bar> rows;
    for (int i = 0; i < bars; ++i) rows.push_back({100, 100, 100, 100, 1, T + int64_t(i) * 60000});
    REQUIRE(host.configure_native(spec("replace-units")).status == NativeSetupStatus::Applied);
    host.run(rows.data(), bars);
    completed(host);
    CHECK(sent == 2 * (bars - 2));
    std::printf("%d bars: %llu sizes counted for %d orders sent anew, want 0\n", bars,
                static_cast<unsigned long long>(counted), sent);
    return counted;
}

void the_same_size_is_not_counted_again() {
    CHECK(counted_in(100) == 0);
    CHECK(counted_in(400) == 0);
}

// 0.1 + 0.2 is one last bit beside 0.3. Both are the same count.
void another_spelling_is_counted() {
    const double sum = 0.1 + 0.2;
    REQUIRE(sum != 0.3);
    Host host;
    no::RequestHandle stop;
    std::uint64_t first = 0, counted = 0;
    host.calculation = [&](Host& h) {
        const Watch watch;
        if (h.calculations == 1) {
            put(h, tx(0.3));
            first = watch.work.counts;
        }
        if (h.calculations == 2) stop = put(h, at(reduce(0.3, "stop"), no::Stop{50}));
        if (h.calculations != 3) return;
        send_anew(h, stop, at(reduce(sum, "stop"), no::Stop{95}));
        counted = watch.work.counts;
    };
    run(host, spec("replace-spelling"), {100, 100, 100, 90});
    completed(host);
    const auto moves = events<no::ReplacedEvent>(host);
    REQUIRE(moves.size() == 1);
    const auto& close = std::get<no::Reduce>(moves.front().successor_request().intent);
    CHECK(std::get<no::ExplicitUnits>(close.size).units == 0.3);
    CHECK(host.rows().size() == 1 && host.lots().empty());
    // The size of a new order always is. A library that counts none of them counts neither.
    CHECK((counted > 0) == (first > 0));
}

// What an entry names beyond its count is still with the order when it opens its lot.
double left_over(bool moved) {
    Host host;
    no::RequestHandle entry;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) entry = put(h, at(tx(1.000000004), no::Limit{moved ? 80.0 : 90.0}));
        if (h.calculations == 2 && moved) send_anew(h, entry, at(tx(1.000000004), no::Limit{90}));
    };
    run(host, spec("replace-rest"), {100, 100, 89, 89});
    completed(host);
    REQUIRE(host.lots().size() == 1);
    std::printf("%s: %.17g beyond the count\n", moved ? "sent anew" : "sent once",
                host.lots().front().uncounted);
    return host.lots().front().uncounted;
}

void the_rest_stays() {
    CHECK(left_over(false) != 0.0);
    CHECK(left_over(true) == left_over(false));
}

// Why nothing is asked: the units of a count are that count again, with nothing beyond it,
// whatever sizes the run takes for the same.
void a_count_is_its_own_count() {
    const order_action::SizeStep step = order_action::quantity_unit;
    std::int64_t looked = 0, other = 0;
    for (std::int64_t count = 1; count < 1'000'000'000'000'000; count += count / 997 + 1) {
        const double units = order_machine::book_units(static_cast<double>(count), step);
        for (const double tolerance : {0.0, 0.5}) {
            const auto again = order_machine::counted_size(units, step, tolerance);
            other += again.units != units || !again.steps || *again.steps != count;
        }
        other += order_machine::beyond_steps(units, count, step) != 0.0;
        ++looked;
    }
    std::printf("%lld counts, %lld of them another one the second time\n",
                static_cast<long long>(looked), static_cast<long long>(other));
    CHECK(looked > 10000 && !other);
}

} // namespace

int main() {
    test("the same size", the_same_size_is_not_counted_again);
    test("another spelling", another_spelling_is_counted);
    test("the rest stays", the_rest_stays);
    test("a count is its own count", a_count_is_its_own_count);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
