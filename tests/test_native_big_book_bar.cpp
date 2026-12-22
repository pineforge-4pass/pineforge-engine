// A bar on which nothing happens reads no order back from the work file.
//
// N orders wait for the fill of one buy far below the market, and N closes hang
// on one lot. The heap keeps the oldest rows of a large book and a work file the
// others, here only such children and closes. The order machine has their prices,
// so a walk at a price has no question for them, however many there are.
//
// On the last bar the price reaches the close that was sent last, which lies in
// the file. It trades there, and the other closes end with the lot.
//
// Source-free: this TU runs in the kernel-only profile.
#include "../src/native_execution_consumer.hpp"
#include "../src/native_order_links.hpp"

#include <pineforge/native_host.hpp>
#include <pineforge/order_action.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <string>
#include <variant>

namespace {

using namespace pineforge;
namespace no = pineforge::native_order;

int failures = 0;
#define CHECK(x)                                                                    \
    do {                                                                            \
        if (!(x)) {                                                                 \
            ++failures;                                                             \
            std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x);            \
        }                                                                           \
    } while (false)

class Host final : public NativeStrategyHost {
public:
    explicit Host(std::size_t count) : count_(count) {}

    std::uint64_t read_back = 0;
    std::size_t waiting = 0, left = 0;
    bool spilled = false;

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        const auto& links = core().book_links();
        switch (bar_++) {
        case 0:
            build();
            break;
        case 1: // the buy far below has gone to sleep on the way here
            before_ = links.read_back;
            break;
        case 2:
            read_back = links.read_back - before_;
            waiting = core().live_size();
            break;
        default:
            left = core().live_size();
        }
    }

private:
    const no::WorkingRequestCore& core() {
        return as_native_consumer(execution_consumer()).request_core();
    }
    no::RequestHandle send(const no::Request& request) {
        const auto sent = submit(request);
        CHECK(sent.handle);
        return sent.handle.value();
    }
    void sell_after(const no::RequestHandle& parent, double limit) {
        no::Request exit{no::Reduce{no::OwnerOpenedUnits{}}, "exit", ""};
        exit.owner = no::WaitForApplied{parent};
        exit.trigger = no::Limit{limit};
        send(exit);
    }
    void build() {
        no::Request buy{no::Transact{1.0}, "buy", ""};
        const auto lot = send(buy);
        buy.trigger = no::Limit{10.0};
        const auto far = send(buy);
        for (std::size_t i = 1; i <= count_; ++i) {
            sell_after(far, 1000.0);
            sell_after(lot, i == count_ ? 101.0 : 1000.0);
        }
        CHECK(std::holds_alternative<no::ExecutionAppliedEvent>(
            execute_current(NativeCurrentExecution{lot})));
        spilled = core().book_spilled();
    }

    std::size_t count_;
    std::uint64_t before_ = 0;
    int bar_ = 0;
};

NativeRunSpec spec() {
    NativeRunSpec spec;
    spec.identity = {"big-book-bar", 1};
    spec.input_tf = spec.script_tf = "5";
    spec.tickerid = "TEST:BIG";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.slot_label_policy = NativeSlotLabelPolicy::FeedTolerant;
    spec.close_execution = NativeCloseExecution::AfterCalculation;
    spec.initial_capital = 1.0e9;
    spec.point_value = 1;
    spec.account_fx = 1;
    spec.price_tick = 0.25;
    return spec;
}

void check(std::size_t count, bool spilled) {
    Host host(count);
    CHECK(host.configure_native(spec()).status == NativeSetupStatus::Applied);
    Bar bars[4]{};
    for (auto& bar : bars) {
        bar.open = bar.high = bar.low = bar.close = 100.0;
        bar.volume = 1.0;
        bar.timestamp = 1736121600000LL + (&bar - bars) * 300000LL;
    }
    bars[3].high = 102.0;
    host.run(bars, 4);
    if (host.native_state().kind != NativeLifecycleKind::Completed) {
        ++failures;
        std::fprintf(stderr, "%zu of each: %s\n", count, host.last_error().c_str());
    }
    std::printf("%zu of each: a bar reads %llu rows back\n", count,
                static_cast<unsigned long long>(host.read_back));
    CHECK(host.spilled == spilled);
    CHECK(host.read_back == 0);
    // The buy, its children and the closes of the lot.
    CHECK(host.waiting == 1 + 2 * count);
    // One close has traded and the others have ended with it.
    CHECK(host.trade_count() == 1);
    CHECK(host.left == 1 + count);
}

}  // namespace

int main() {
    try {
        check(100, false);
        check(400, false);
        check(2200, true);
    } catch (const std::exception& error) {
        ++failures;
        std::fprintf(stderr, "big book: %s\n", error.what());
    }
    return failures == 0 ? 0 : 1;
}
