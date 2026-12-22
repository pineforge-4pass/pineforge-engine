// A print that reaches no waiting order must not read the level index. The
// first level of each list stands beside it and is read again only after it
// has left, however many prints pass. Orders that come, go and move at random
// then prove that both ways of matching still agree.
#define PINEFORGE_DORMANT_BOOK_NO_MAIN
#include "test_native_dormant_book_transcript.cpp"
#include "../src/command_scratch_production.hpp"

namespace {
using namespace dormant_test;
namespace detail = pineforge::detail;

// Counts every page the index reads, also one that is still in memory.
struct Pages {
    std::size_t read = 0;
    std::size_t written = 0;
    detail::ScratchIoObserver previous;
    Pages() : previous(detail::set_command_scratch_io_observer({this, charge})) {}
    ~Pages() { detail::set_command_scratch_io_observer(previous); }
    Pages(const Pages&) = delete;
    Pages& operator=(const Pages&) = delete;
    static void charge(void* context, const detail::ScratchIoCharge& c) noexcept {
        auto& self = *static_cast<Pages*>(context);
        if (c.operation == detail::ScratchIoOperation::read_page) ++self.read;
        if (c.operation == detail::ScratchIoOperation::write_page) ++self.written;
    }
};

no::Request order(double units, no::Trigger trigger) {
    no::Request r{no::Transact{units}, "waiting", ""};
    r.trigger = trigger;
    return r;
}

// Sends its orders at the close of the first bar and leaves them alone.
class WaitHost final : public NativeStrategyHost {
public:
    WaitHost(const Pages& pages, std::vector<no::Request> orders)
        : pages_(pages), orders_(std::move(orders)) {}
    std::vector<std::size_t> read; // pages up to the close of each bar

    NativeExecutionConsumer& consumer() { return as_native_consumer(execution_consumer()); }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        read.push_back(pages_.read);
        if (read.size() != 1) return;
        for (const auto& r : orders_)
            require(submit(r).handle.has_value(), "waiting order refused");
    }

private:
    const Pages& pages_;
    std::vector<no::Request> orders_;
};

struct Waited {
    std::vector<std::size_t> read;
    std::uint64_t joined, woken;
};

Waited run_waiting(const std::vector<no::Request>& orders, const std::vector<Bar>& bars,
                   std::uint32_t penetration = 0) {
    Pages pages;
    WaitHost h(pages, orders);
    auto spec = specification();
    spec.limit_fill_penetration_ticks = penetration;
    require(h.configure_native(spec).status == NativeSetupStatus::Applied,
            "waiting run configuration refused");
    h.run(bars.data(), static_cast<int>(bars.size()));
    require(h.native_state().kind == NativeLifecycleKind::Completed, h.last_error().c_str());
    require(h.trade_count() == 0 && h.physical_position().signed_units == 0,
            "a waiting order was filled");
    const auto& c = h.consumer();
    require(c.eager_points() == 0 && c.fast_points() > 0 && c.index_poisonings() == 0
                && pages.written > 0 && h.read.size() == bars.size(),
            "the waiting run did not use the level index");
    std::printf("waiting orders=%zu bars=%zu joined=%llu woken=%llu pages read=%zu, after the third bar=%zu\n",
                orders.size(), bars.size(), static_cast<unsigned long long>(c.dormant_rows()),
                static_cast<unsigned long long>(c.wakes_by_price()), h.read.back(),
                h.read.back() - h.read[2]);
    return {h.read, c.dormant_rows(), c.wakes_by_price()};
}

std::vector<Bar> flat(std::size_t count) {
    std::vector<Bar> bars;
    for (std::size_t i = 0; i < count; ++i)
        bars.push_back({100, 101, 100, 100, 1, start + static_cast<std::int64_t>(i) * 300000});
    return bars;
}

// The last read belongs to the join, after 8 bars and after 512.
void far_orders_read_nothing(const std::vector<no::Request>& orders) {
    const auto few = run_waiting(orders, flat(8));
    const auto many = run_waiting(orders, flat(512));
    for (const auto& run : {few, many}) {
        require(run.joined == orders.size() && run.woken == 0, "a far order did not stay dormant");
        require(run.read.back() == run.read[2], "a print out of reach read the level index");
    }
    require(few.read.back() == many.read.back(), "the reads grow with the number of bars");
}

// The low touches the limit twice without trading through it.
void near_order_joins_again() {
    auto bars = flat(24);
    bars[8].low = bars[16].low = 99;
    const auto run = run_waiting({order(1, no::Limit{99})}, bars, 5);
    require(run.woken == 2 && run.joined == 3, "a touched limit did not leave and join again");
    for (const std::size_t from : {4, 12, 20})
        require(run.read[from + 3] == run.read[from],
                "a print between the touches read the level index");
}

// Levels one to twelve ticks from the last close: some are reached at once,
// some later, and a new order is often the first of its list.
class WanderHost final : public NativeStrategyHost {
public:
    WanderHost(std::uint64_t seed, bool enabled) : rng_(seed) {
        set_broker_state_hash_recording(true);
        consumer().set_match_dormant(enabled);
    }
    Trace trace;

    NativeExecutionConsumer& consumer() { return as_native_consumer(execution_consumer()); }
    const std::vector<std::uint64_t>& recorded_hashes() const { return broker_state_hashes_; }
    void on_native_bar(const Bar& bar, const NativeDecisionContext&) override {
        snapshot(*this, trace, 60);
        const auto& core = consumer().request_core();
        for (int left = rng_.below(4); left > 0; --left) {
            const int action = core.live_size() < 4 ? 0 : rng_.below(4);
            if (action < 2) {
                require(submit(around(bar.close)).handle.has_value(), "wandering order refused");
                continue;
            }
            const auto handle = core.live_at(rng_.next() % core.live_size()).handle();
            if (action == 2) {
                trace.add(62, static_cast<std::uint64_t>(cancel(handle).status));
                continue;
            }
            no::ReplaceOptions options;
            options.keep_handle = rng_.percent(50);
            trace.add(63, static_cast<std::uint64_t>(
                replace(handle, around(bar.close), options).status));
        }
    }
    void on_native_applied(const no::ExecutionAppliedEvent&, const NativeDecisionContext&) override {
        snapshot(*this, trace, 61);
    }

private:
    no::Request around(double price) {
        const double units = rng_.percent(50) ? 1 : -1;
        const double away = units * k3_book::ticks(rng_.between(1, 12));
        switch (rng_.below(3)) {
        case 0: return order(units, no::Limit{price - away});
        case 1: return order(units, no::Stop{price + away});
        default: return order(units, no::StopLimit{price + away, price - away});
        }
    }
    k3_book::Rng rng_;
};

std::vector<Bar> walk(std::uint64_t seed) {
    k3_book::Rng rng(seed + 1000);
    auto bars = flat(400);
    long last = 400;
    for (auto& bar : bars) {
        const long open = last + rng.between(-2, 2);
        const long close = std::clamp(open + rng.between(-6, 6), 200L, 600L);
        bar.open = k3_book::ticks(open);
        bar.high = k3_book::ticks(std::max(open, close) + rng.below(5));
        bar.low = k3_book::ticks(std::min(open, close) - rng.below(5));
        bar.close = k3_book::ticks(close);
        last = close;
    }
    return bars;
}

Trace wander(std::uint64_t seed, bool enabled) {
    WanderHost h(seed, enabled);
    require(h.configure_native(specification()).status == NativeSetupStatus::Applied,
            "wandering run configuration refused");
    const auto bars = walk(seed);
    h.run(bars.data(), static_cast<int>(bars.size()));
    require(h.native_state().kind == NativeLifecycleKind::Completed, h.last_error().c_str());
    const auto& c = h.consumer();
    require(c.index_poisonings() == 0, "a first level named an order that had left");
    if (enabled)
        require(c.dormant_rows() > 100 && c.wakes_by_price() > 50 && h.trade_count() > 20,
                "too few wandering orders waited, woke or closed a trade");
    finish(h, h.trace);
    return std::move(h.trace);
}
} // namespace

int main() {
    try {
        far_orders_read_nothing({order(1, no::Limit{50})});
        far_orders_read_nothing({order(1, no::Limit{49}), order(1, no::Limit{50}),
                                 order(-1, no::Limit{201}), order(-1, no::Limit{200}),
                                 order(-1, no::Stop{48}), order(-1, no::StopLimit{47, 46}),
                                 order(1, no::Stop{203}), order(1, no::StopLimit{202, 204})});
        near_order_joins_again();
        for (std::uint64_t seed = 1; seed <= 12; ++seed)
            require(wander(seed, false).words == wander(seed, true).words,
                    "eager and dormant transcripts of wandering orders differ");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "test_native_dormant_book_first_level: %s\n", e.what());
        return 1;
    }
}
