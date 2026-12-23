// A bar on which nothing can trade costs one question to the book, not a round.
#include "order_link_replay.hpp"

#include <pineforge/order_action.hpp>

#include <cstdint>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using order_action::TradeWork;

enum class Kind { Flat, FarOrder, Held, FarExit };
constexpr double absent = std::numeric_limits<double>::quiet_NaN();
constexpr int measured = 100;

void require(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(what);
}

class Quiet final : public source::PineStrategyHost {
public:
    explicit Quiet(Kind kind) : kind_(kind) {
        attach_pine_execution_adapter();
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.25);
        source::PineStrategyConfig config;
        config.initial_capital = 10000;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        const bool holds = kind_ == Kind::Held || kind_ == Kind::FarExit;
        if (i > 2) {
            const auto& book = source::OrderLinkTest::active(link_).machine;
            require(book.lots().size() == (holds ? 1u : 0u)
                    && book.orders().size() == (kind_ == Kind::FarOrder ? 1u : 0u)
                    && book.exit_count() == (kind_ == Kind::FarExit ? 1u : 0u), "unexpected book");
            marks += work.marks;
            rounds += work.rounds;
            ++bars;
        }
        work = {};
        if (!i && kind_ == Kind::FarOrder) strategy_entry("far", true, 50, absent, 1);
        if (!i && holds) strategy_entry("held", true, absent, absent, 1);
        if (i == 1 && kind_ == Kind::FarExit) strategy_exit("pair", "held", 160, 50);
    }

    TradeWork work;
    std::uint64_t marks = 0, rounds = 0;
    int bars = 0;

private:
    Kind kind_;
};

// The driver and the script each keep a book. Each puts the four prices of
// the bar on their ticks and looks once more at the close: 2 * (4 + 1).
bool count(Kind kind, const char* name) {
    std::vector<Bar> feed;
    for (int i = 0; i < measured + 3; ++i)
        feed.push_back({100, 103, 98, 101, 1, 1736121600000LL + i * 60000});
    Quiet host(kind);
    {
        struct Borrowed {
            TradeWork* before;
            ~Borrowed() { TradeWork::active = before; }
        } borrowed{std::exchange(TradeWork::active, &host.work)};
        host.run(feed.data(), static_cast<int>(feed.size()));
    }
    // Where nothing is held the bar needs no price on a tick at all; a lot has at least its close.
    const bool holds = kind == Kind::Held || kind == Kind::FarExit;
    if (!host.last_error().empty() || host.bars != measured || (holds && !host.marks)) {
        std::fprintf(stderr, "NOT COMPARED %s: bars %d/%d, marks %llu, error [%s]\n", name, host.bars,
                     measured, static_cast<unsigned long long>(host.marks), host.last_error().c_str());
        return false;
    }
    const bool ok = host.marks <= 10u * measured && !host.rounds;
    std::printf("%s%s: %d bars, %llu prices put on a tick (at most %d), %llu rounds (0)\n",
                ok ? "" : "FAIL ", name, measured, static_cast<unsigned long long>(host.marks),
                10 * measured, static_cast<unsigned long long>(host.rounds));
    return ok;
}
} // namespace

int main() try {
    bool ok = count(Kind::Flat, "nothing held");
    ok &= count(Kind::FarOrder, "one far order");
    ok &= count(Kind::Held, "one lot");
    ok &= count(Kind::FarExit, "one lot with a far exit");
    return ok ? 0 : 1;
} catch (const std::exception& error) {
    std::fprintf(stderr, "FAIL test_quiet_bar_work: %s\n", error.what());
    return 1;
}
