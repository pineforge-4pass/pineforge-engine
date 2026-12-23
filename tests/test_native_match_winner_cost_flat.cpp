// An order that trades is found without a walk over the others, and a price reads
// none of the orders that it only passes.
//
// With more than 4,096 orders (kBookMax, src/native_order.cpp) the rest of the
// book lies in a file. WorkingRequestCore::live_at(rank) walks it from the front,
// one step for each row that it passes. A search by an order's handle walks
// nothing and reads one row back. WorkingRequestCore::book_lookup_reads counts
// both. A walk over live() in the order of the queue is no lookup and is not
// counted.
//
// The run: bar 1 places N buy limits that no price reaches, then K = 50 that bar 2
// reaches, so that these lie in the file too. All 50 trade at one price.
// N = 8,192 and N = 32,768. The steps are the same for both books. Up to the
// first fill each of them reads fewer rows than one price passes in the file.
// Over the whole of bar 2 a book four times the size reads as many rows, but for
// one at each of the bar's four prices.
#include "../src/native_execution_consumer.hpp"

#include <pineforge/native_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <string>
#include <vector>

namespace {

using namespace pineforge;
namespace no = pineforge::native_order;

int failures = 0;
int checks = 0;
#define CHECK(x)                                                                    \
    do {                                                                            \
        ++checks;                                                                   \
        if (!(x)) {                                                                 \
            ++failures;                                                             \
            std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x);            \
        }                                                                           \
    } while (false)

constexpr std::size_t kResidentRows = 4096;   // kBookMax, src/native_order.cpp
constexpr std::size_t kWinners = 50;          // fills at one point
constexpr double kReach = 99.75;              // bar 2's low is below it
// Bar 2's matched points: its open and its three path segments
// (deliver_confirmed_script; close_execution is NextEligiblePoint).
constexpr std::uint64_t kBarPoints = 4;

no::Request limit_buy(double price, const char* label) {
    no::Request request{no::Transact{1.0}, label, ""};
    request.trigger = no::Limit{price};
    return request;
}

// The core's lookup reads at one moment of the run.
struct Reads {
    std::uint64_t rows = 0;     // spilled rows the core's lookups read back
    std::uint64_t steps = 0;    // table steps the core's lookups walked
};

// rows + steps read from `from` to `to`.
std::uint64_t total_between(const Reads& from, const Reads& to) {
    return (to.rows - from.rows) + (to.steps - from.steps);
}

struct Cost {
    std::size_t book = 0;
    std::size_t fills = 0;
    std::size_t rejected = 0;
    std::uint64_t steps = 0;    // table steps the core's lookups walked
    std::uint64_t rows = 0;     // spilled rows the core's lookups read back
    bool spilled_when_placed = false;
    Reads placed;               // once bar 1 has placed the book
    Reads first_fill;           // at the first fill of bar 2
    Reads end;                  // once the run is over
    bool completed = false;
    std::string error;
};

class CostHost final : public NativeStrategyHost {
public:
    explicit CostHost(std::size_t resting) : resting_(resting) {}

    Cost cost;

    // execution_consumer() is protected on the engine: read it from inside the host.
    auto lookup_reads() {
        return as_native_consumer(execution_consumer()).request_core().book_lookup_reads();
    }
    Reads reads_now() {
        const auto reads = lookup_reads();
        Reads now;
        now.rows = reads.rows;
        now.steps = reads.steps;
        return now;
    }
    bool book_spilled() {
        return as_native_consumer(execution_consumer()).request_core().book_spilled();
    }

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        if (++bar_ != 1) return;
        for (std::size_t i = 0; i != resting_; ++i) {
            place(limit_buy(50.0 - static_cast<double>(i % 100) * 0.25, "rest"));
        }
        for (std::size_t i = 0; i != kWinners; ++i) place(limit_buy(kReach, "reach"));
        cost.book = native_working_requests().size();
        cost.spilled_when_placed = book_spilled();
        cost.placed = reads_now();
    }

    void on_native_applied(const no::ExecutionAppliedEvent&, const NativeDecisionContext&) override {
        if (++cost.fills == 1) cost.first_fill = reads_now();
    }

private:
    void place(const no::Request& request) {
        if (!submit(request).handle) ++cost.rejected;
    }

    std::size_t resting_;
    int bar_ = 0;
};

std::vector<Bar> tape() {
    const std::int64_t t0 = 1736121600000LL;
    const double rows[2][4] = {
        {100.0, 100.0, 100.0, 100.0},   // bar 1: the book is placed at its close
        {100.0, 100.0, 99.0, 99.5},     // bar 2: every reachable order fills
    };
    std::vector<Bar> bars;
    for (int index = 0; index != 2; ++index) {
        Bar bar{};
        bar.open = rows[index][0];
        bar.high = rows[index][1];
        bar.low = rows[index][2];
        bar.close = rows[index][3];
        bar.volume = 1.0;
        bar.timestamp = t0 + static_cast<std::int64_t>(index) * 300000;
        bars.push_back(bar);
    }
    return bars;
}

NativeRunSpec spec() {
    NativeRunSpec spec;
    spec.identity = {"b1-05-winner-cost", 1};
    spec.input_tf = "5";
    spec.script_tf = "5";
    spec.tickerid = "TEST:B105";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.slot_label_policy = NativeSlotLabelPolicy::FeedTolerant;
    spec.initial_capital = 1.0e9;
    spec.point_value = 1;
    spec.account_fx = 1;
    spec.price_tick = 0.25;
    return spec;
}

Cost run(std::size_t resting) {
    CostHost host(resting);
    const auto setup = host.configure_native(spec());
    if (setup.status != NativeSetupStatus::Applied) {
        host.cost.error = "configure_native refused the spec";
        return host.cost;
    }
    const std::vector<Bar> bars = tape();
    host.run(bars.data(), static_cast<int>(bars.size()));
    host.cost.completed = host.native_state().kind == NativeLifecycleKind::Completed;
    host.cost.error = host.last_error();
    const auto reads = host.lookup_reads();
    host.cost.steps = reads.steps;
    host.cost.rows = reads.rows;
    host.cost.end = host.reads_now();
    return host.cost;
}

void check_run(const Cost& cost, std::size_t resting) {
    if (!cost.completed) std::fprintf(stderr, "N=%zu: %s\n", resting, cost.error.c_str());
    CHECK(cost.completed);
    CHECK(cost.rejected == 0);
    CHECK(cost.book == resting + kWinners);
    CHECK(cost.book > kResidentRows);          // the winners stand outside the heap
    CHECK(cost.spilled_when_placed);           // bar 2 meets a book with rows in the file
    CHECK(cost.fills == kWinners);
}

void print_window(const char* name, const Cost& small, const Cost& large, const Reads& small_to,
                  const Reads& large_to) {
    std::printf("%s: rows %llu -> %llu, steps %llu -> %llu, total %llu -> %llu\n", name,
                static_cast<unsigned long long>(small_to.rows - small.placed.rows),
                static_cast<unsigned long long>(large_to.rows - large.placed.rows),
                static_cast<unsigned long long>(small_to.steps - small.placed.steps),
                static_cast<unsigned long long>(large_to.steps - large.placed.steps),
                static_cast<unsigned long long>(total_between(small.placed, small_to)),
                static_cast<unsigned long long>(total_between(large.placed, large_to)));
}

}  // namespace

int main() {
    try {
        const Cost small = run(8192);
        const Cost large = run(32768);
        check_run(small, 8192);
        check_run(large, 32768);
        std::printf("lookup steps %llu -> %llu, rows %llu -> %llu, for %zu winners\n",
                    static_cast<unsigned long long>(small.steps),
                    static_cast<unsigned long long>(large.steps),
                    static_cast<unsigned long long>(small.rows),
                    static_cast<unsigned long long>(large.rows), kWinners);
        // The table steps per winner do not depend on the book: the same for
        // a book four times the size.
        if (small.fills == kWinners && large.fills == kWinners) {
            CHECK(small.steps / kWinners == large.steps / kWinners);
            CHECK(small.steps % kWinners == large.steps % kWinners);
            print_window("up to the first fill", small, large, small.first_fill, large.first_fill);
            print_window("bar 2", small, large, small.end, large.end);
            // The prices up to there pass every order in the file and look none up.
            const std::uint64_t small_spilled = small.book - kResidentRows;
            const std::uint64_t large_spilled = large.book - kResidentRows;
            CHECK(total_between(small.placed, small.first_fill) < small_spilled);
            CHECK(total_between(large.placed, large.first_fill) < large_spilled);
            // Each order that trades is looked up by its handle, so what bar 2
            // reads does not grow with the book.
            const std::uint64_t small_bar = total_between(small.placed, small.end);
            const std::uint64_t large_bar = total_between(large.placed, large.end);
            CHECK(large_bar <= small_bar + kBarPoints);
            CHECK(small_bar <= large_bar + kBarPoints);
        }
    } catch (const std::exception& error) {
        ++failures;
        std::fprintf(stderr, "winner cost: %s\n", error.what());
    }
    std::printf("test_native_match_winner_cost_flat: %d checks, %d failures\n", checks,
                failures);
    return failures == 0 ? 0 : 1;
}
