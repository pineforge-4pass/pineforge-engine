// A bar reads no order back from the work file that it has no question for.
//
// The heap keeps the oldest rows of a large book and a work file the others. The
// order machine has the prices of them all. Three books are walked through four bars:
//
//   Children  N orders wait for the fill of one buy far below the market, and N closes
//             hang on one lot. A quiet bar reads none of them. On the last bar the
//             price reaches the close that was sent last, which lies in the file. It
//             trades there, and the other closes end with the lot.
//   Buys      One calculation sends N buys far below the market and a sale above it.
//             The rows in the file have not been to sleep yet. The next price puts
//             them to sleep, and a quiet bar after it reads none. On the last bar the
//             sale trades out of the file.
//   Closes    N closes hang on one lot and never sleep, so they fill the heap. What a
//             later calculation sends goes into the file awake: a buy far below and a
//             buy at market. The next bar reads those two, however many closes there are.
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

enum class Book { Children, Buys, Closes };

class Host final : public NativeStrategyHost {
public:
    Host(Book book, std::size_t count) : book_(book), count_(count) {}

    std::uint64_t quiet = 0, last = 0;  // rows read back on the third bar and on the fourth
    std::size_t waiting = 0, left = 0;
    bool spilled = false;

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        const auto& links = core().book_links();
        switch (bar_++) {
        case 0:
            build();
            spilled = core().book_spilled();
            break;
        case 1: // what rests far away has gone to sleep on the way here
            if (book_ == Book::Closes) {
                send(far_buy());
                send(no::Request{no::Transact{1.0}, "buy", ""});
                send(far_buy());
            }
            break;
        case 2:
            quiet = links.read_back - before_;
            waiting = core().live_size();
            // These three push the sale out of the heap.
            if (book_ == Book::Buys)
                for (int i = 0; i < 3; ++i) send(far_buy());
            break;
        default:
            last = links.read_back - before_;
            left = core().live_size();
        }
        before_ = links.read_back;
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
    static no::Request far_buy() {
        no::Request buy{no::Transact{1.0}, "far", ""};
        buy.trigger = no::Limit{10.0};
        return buy;
    }
    void sell_after(const no::RequestHandle& parent, double limit) {
        no::Request exit{no::Reduce{no::OwnerOpenedUnits{}}, "exit", ""};
        exit.owner = no::WaitForApplied{parent};
        exit.trigger = no::Limit{limit};
        send(exit);
    }
    void build() {
        if (book_ == Book::Buys) {
            for (std::size_t i = 0; i < count_; ++i) send(far_buy());
            no::Request sale{no::Transact{-1.0}, "sale", ""};
            sale.trigger = no::Limit{101.0};
            send(sale);
            return;
        }
        const bool children = book_ == Book::Children;
        const auto lot = send(no::Request{no::Transact{1.0}, "buy", ""});
        const auto far = send(far_buy());
        for (std::size_t i = 1; i <= count_; ++i) {
            if (children) sell_after(far, 1000.0);
            sell_after(lot, children && i == count_ ? 101.0 : 1000.0);
        }
        CHECK(std::holds_alternative<no::ExecutionAppliedEvent>(
            execute_current(NativeCurrentExecution{lot})));
    }

    Book book_;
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

struct Reads {
    std::uint64_t quiet, last;
};

// So many orders wait on the third bar and on the fourth, and so many units are held then.
struct Expected {
    std::size_t waiting, left;
    double units;
    int trades;
};

Reads run(Book book, const char* name, std::size_t count, bool spilled, const Expected& expected) {
    Host host(book, count);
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
        std::fprintf(stderr, "%s, %zu: %s\n", name, count, host.last_error().c_str());
    }
    std::printf("%s, %zu: the third bar reads %llu rows back, the fourth %llu\n", name, count,
                static_cast<unsigned long long>(host.quiet),
                static_cast<unsigned long long>(host.last));
    CHECK(host.spilled == spilled);
    CHECK(host.waiting == expected.waiting);
    CHECK(host.left == expected.left);
    CHECK(host.physical_position().signed_units == expected.units);
    CHECK(host.trade_count() == expected.trades);
    return {host.quiet, host.last};
}

// The buy, its children and the closes of the lot. One close has traded, and the others
// have ended with it.
void children(std::size_t count, bool spilled) {
    CHECK(run(Book::Children, "children", count, spilled, {1 + 2 * count, 1 + count, 0.0, 1}).quiet == 0);
}

// The buys and the sale; three more buys, and the sale has opened a short lot.
Reads buys(std::size_t count) {
    return run(Book::Buys, "buys", count, true, {count + 1, count + 3, -1.0, 0});
}

// The closes and three buys far below. The buy at market is the second lot.
Reads closes(std::size_t count) {
    return run(Book::Closes, "closes", count, true, {count + 3, count + 3, 2.0, 0});
}

}  // namespace

int main() {
    try {
        children(100, false);
        children(400, false);
        children(2200, true);

        const auto few_buys = buys(4200), more_buys = buys(4800);
        CHECK(few_buys.quiet == 0 && more_buys.quiet == 0);
        CHECK(few_buys.last == more_buys.last);

        const auto few_closes = closes(4200), more_closes = closes(4800);
        CHECK(few_closes.quiet == more_closes.quiet);
        CHECK(few_closes.last == 0 && more_closes.last == 0);
    } catch (const std::exception& error) {
        ++failures;
        std::fprintf(stderr, "big book: %s\n", error.what());
    }
    return failures == 0 ? 0 : 1;
}
