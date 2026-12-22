// Exercise the host's live opening first, then OriginRoster's storage contract.
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/run_failure.hpp>
#include "order_link_replay.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double kNa = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t kStart = 1736121600000LL;

int checks = 0;
int failures = 0;
#define CHECK(condition) do {                                                  \
    ++checks;                                                                 \
    if (!(condition)) {                                                       \
        std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #condition); \
        ++failures;                                                           \
    }                                                                         \
} while (false)

// The existing ordering witnesses use this explicit-instantiation access
// pattern as well. No production fixture switch or public API is added.
template<class Tag, auto Member>
struct PrivateAccess {
    friend auto access(Tag) { return Member; }
};
struct PositionsTag { friend auto access(PositionsTag); };
template struct PrivateAccess<PositionsTag, &source::OriginRoster::positions_>;

std::vector<Bar> tape(int count) {
    std::vector<Bar> bars;
    bars.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i)
        bars.push_back({100.0, 101.0, 99.0, 100.0, 1.0, kStart + i * 60000LL});
    return bars;
}

class HeldOriginHost final : public source::PineStrategyHost {
public:
    static constexpr int kCancelled = 24;
    static constexpr int kCloseBar = kCancelled * 4 + 8;

    HeldOriginHost() {
        source::PineStrategyConfig config;
        config.initial_capital = 1000000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.process_orders_on_close = true;
        config.pyramiding = 2;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.25);
    }

    const auto& run_state() const { return source::OrderLinkTest::active(link_); }

    std::uint64_t opening = 0;
    int cancelled = 0;

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        const auto& run = run_state();
        const auto& orders = run.machine.orders();
        const auto& lots = run.machine.lots();
        if (i == 0) {
            strategy_entry("entry", true, kNa, kNa, 1.0);
            opening = orders.at(0).place;
            CHECK(opening != 0);
        }
        if (i >= 4 && i < kCloseBar - 4) {
            if (i % 4 == 0) strategy_entry("entry", true, 50.0, kNa, 1.0);
            if (i % 4 == 2) {
                // Rules 5 and 8: cancel the younger order, not the filled lot.
                CHECK(orders.size() == 1 && orders.front().terms.key == "entry"
                      && orders.front().place > opening);
                strategy_cancel("entry");
                CHECK(orders.empty());
                CHECK(lots.size() == 1 && lots.front().number == opening);
                ++cancelled;
            }
        }
        if (i == kCloseBar) {
            // Rules 3a and 16: the first fill still owns the sole live lot.
            CHECK(cancelled == kCancelled);
            CHECK(lots.size() == 1 && lots.front().id == "entry" && lots.front().number == opening);
            CHECK(run.entry_lots.size() == 1 && run.entry_lots.front().ticket == opening
                  && run.entry_lots.front().opening == opening);
            CHECK(run.openings.size() == 1 && run.list_index(opening) == std::size_t{0});
            CHECK(live_position_size() == 1.0);
            strategy_close_all();
        }
    }
};

void the_oldest_opening_survives_cancellation_until_close() {
    HeldOriginHost host;
    const auto bars = tape(HeldOriginHost::kCloseBar + 9);
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    CHECK(host.last_error().empty());
    // Rules 7 and 15: the trade keeps its origin after the live indexes release it.
    CHECK(host.trade_count() == 1 && host.get_trade(0).entry_incarnation == host.opening);
    const auto& run = host.run_state();
    CHECK(run.machine.lots().empty() && run.machine.orders().empty());
    CHECK(run.entry_lots.empty() && run.openings.empty());
}

native_order::RequestHandle handle(std::uint64_t incarnation, std::uint64_t run = 7) {
    return {{"cr150-l19d", run}, incarnation};
}

template<class Action>
void expect_invariant(Action action) {
    bool caught = false;
    try {
        action();
    } catch (const std::logic_error& error) {
        caught = true;
        CHECK(classify_run_failure(error).code == RunFailureCode::engine_invariant);
    }
    CHECK(caught);
}

std::uint64_t fold(std::uint64_t digest, std::uint64_t incarnation) {
    return (digest ^ incarnation) * 1099511628211ULL;
}

void global_positions_duplicates_and_invalid_reads() {
    source::OriginRoster roster;
    CHECK(roster.empty());
    CHECK(roster.base() == 0);
    expect_invariant([&] { (void)roster[0]; });
    expect_invariant([&] { (void)roster.back(); });
    const auto a = handle(10), b = handle(20), c = handle(10, 8), d = handle(30);
    const std::vector<native_order::RequestHandle> model{a, b, a, c, d};
    std::uint64_t digest = 1469598103934665603ULL;
    for (const auto& member : model) {
        roster.push_back(member);
        digest = fold(digest, member.incarnation);
    }
    std::vector<std::size_t> positions;
    roster.append_positions_of(a, positions);
    CHECK(positions == std::vector<std::size_t>({0, 2}));
    CHECK(*roster.positions_of(10) == std::vector<std::size_t>({0, 2, 3}));
    roster.retire_before(2);
    CHECK(roster.base() == 2);
    CHECK(roster.size() == model.size());
    CHECK(roster.digest() == digest);
    CHECK(roster.members() == std::vector<native_order::RequestHandle>({a, c, d}));
    CHECK(roster[2] == a);
    CHECK(roster.back() == d);
    CHECK(roster.positions_of(20) == nullptr);
    CHECK(*roster.positions_of(10) == std::vector<std::size_t>({2, 3}));
    positions.clear();
    roster.append_positions_of(a, positions);
    roster.append_positions_of(c, positions);
    CHECK(positions == std::vector<std::size_t>({2, 3}));
    CHECK(std::vector<native_order::RequestHandle>(roster.rbegin(), roster.rend())
          == std::vector<native_order::RequestHandle>({d, c, a}));
    expect_invariant([&] { (void)roster[1]; });
    expect_invariant([&] { (void)roster[5]; });
    expect_invariant([&] { roster.retire_before(1); });
    expect_invariant([&] { roster.retire_before(6); });
    roster.retire_before(5);
    CHECK(roster.base() == roster.size());
    CHECK(roster.members().empty());
    CHECK(!roster.empty()); // Logical history is still nonempty.
    CHECK(roster.begin() == roster.end());
    CHECK(roster.rbegin() == roster.rend());
    CHECK(roster.digest() == digest);
    CHECK(roster.positions_of(10) == nullptr);
    expect_invariant([&] { (void)roster.back(); });
    roster.push_back(b);
    CHECK(roster.size() == 6);
    CHECK(roster[5] == b);
    CHECK(*roster.positions_of(20) == std::vector<std::size_t>({5}));
    CHECK(roster.digest() == fold(digest, b.incarnation));
    const auto copied = roster;
    roster.retire_before(roster.size());
    CHECK(copied[5] == b);
    roster = source::OriginRoster{};
    CHECK(roster.empty());
    CHECK(roster.base() == 0);
    CHECK(roster.digest() == 1469598103934665603ULL);
}

void historical_capacities_and_lookup_nodes_are_released() {
    source::OriginRoster roster;
    constexpr std::size_t count = 8192;
    for (std::size_t i = 0; i < count; ++i) roster.push_back(handle(i + 1));
    const auto& index = roster.*access(PositionsTag{});
    const auto old_buckets = index.bucket_count();
    roster.retire_before(count - 2);
    CHECK(roster.members().size() == 2);
    CHECK(roster.members().capacity() <= 8);
    CHECK(index.size() == 2);
    CHECK(index.bucket_count() < old_buckets / 4);
    roster.retire_before(count);
    CHECK(roster.members().capacity() == 0);
    CHECK(index.empty());
    const source::OriginRoster empty;
    CHECK(index.bucket_count() == (empty.*access(PositionsTag{})).bucket_count());

    // Duplicate incarnations share an inner position vector; dropping its
    // prefix must free that vector's old peak too.
    const auto repeated = handle(42);
    for (std::size_t i = 0; i < count; ++i) roster.push_back(repeated);
    roster.retire_before(roster.size() - 1);
    const auto* positions = roster.positions_of(42);
    CHECK(positions != nullptr);
    if (positions) {
        CHECK(*positions == std::vector<std::size_t>({2 * count - 1}));
        CHECK(positions->capacity() <= 4);
    }
}

void operation_streams_match_an_append_only_reference() {
    for (std::uint64_t seed = 1; seed <= 32; ++seed) {
        std::uint64_t random = seed;
        const auto next = [&] {
            random ^= random << 13; random ^= random >> 7; random ^= random << 17;
            return random;
        };
        source::OriginRoster roster;
        std::vector<native_order::RequestHandle> model;
        std::size_t base = 0;
        std::uint64_t digest = 1469598103934665603ULL;
        for (int step = 0; step < 256; ++step) {
            if (next() % 4 != 0) {
                const auto incarnation = next() % 8;
                const auto member = handle(incarnation, 1 + next() % 2);
                roster.push_back(member);
                model.push_back(member);
                digest = fold(digest, member.incarnation);
            } else {
                base += static_cast<std::size_t>(next() % (model.size() - base + 1));
                roster.retire_before(base);
            }
            CHECK(roster.base() == base);
            CHECK(roster.size() == model.size());
            CHECK(roster.digest() == digest);
            CHECK(roster.members() == std::vector<native_order::RequestHandle>(
                model.begin() + static_cast<std::ptrdiff_t>(base), model.end()));
            for (std::uint64_t incarnation = 0; incarnation < 8; ++incarnation) {
                std::vector<std::size_t> expected;
                for (std::size_t i = base; i < model.size(); ++i)
                    if (model[i].incarnation == incarnation) expected.push_back(i);
                const auto* actual = roster.positions_of(incarnation);
                CHECK(expected.empty() ? actual == nullptr : actual && *actual == expected);
                for (std::uint64_t run = 1; run <= 2; ++run) {
                    const auto member = handle(incarnation, run);
                    expected.clear();
                    for (std::size_t i = base; i < model.size(); ++i)
                        if (model[i] == member) expected.push_back(i);
                    std::vector<std::size_t> actual_positions;
                    roster.append_positions_of(member, actual_positions);
                    CHECK(actual_positions == expected);
                }
            }
        }
    }
}

} // namespace

int main() {
    the_oldest_opening_survives_cancellation_until_close();
    global_positions_duplicates_and_invalid_reads();
    historical_capacities_and_lookup_nodes_are_released();
    operation_streams_match_an_append_only_reference();
    std::printf("OriginRoster retirement: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
