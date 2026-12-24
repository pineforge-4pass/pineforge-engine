// SPDX-License-Identifier: Apache-2.0
//
// Counts the rows that a call with the name of a lot goes over: lots, calls and
// calls that have ended. A grid gives every lot a name of its own and sends one exit
// for each on every bar. Such a call has one lot to look at, and it costs no more
// when many others are open.
#include <orders/exits.hpp>
#include <pineforge/order_action.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <stdexcept>
#include <string>

namespace {
using namespace pine::orders;
using pineforge::order_action::TradeWork;

class Grid {
public:
    explicit Grid(int lots) : lots_(lots) { settings_.close_by_id = true; }

    bool check() {
        TradeWork::active = &work_;
        desk_.start_calculation(100);
        for (int i = 0; i < lots_; ++i) desk_.order({name(i), name(i)}, om::Side::Buy, 10);
        trade(static_cast<std::size_t>(lots_));
        bool good = exits("the first exits", 20);
        good &= exits("the same exits again", 20);
        good &= exits("exits at other prices", 21);

        desk_.start_calculation(100);
        const auto before = work_.asked;
        pine::orders::close(desk_, settings_, {100, 1e6, 1, false}, {name(0), 1});
        good &= few("a close by name", work_.asked - before, 1);
        trade(1);
        closed_ = 1;
        good &= exits("the same exits after a lot has left", 21);
        TradeWork::active = nullptr;
        return good;
    }

private:
    // Whatever is asked for a call finds its rows in a few steps. A list that has
    // changed is gone over a few times before that, once for all calls.
    static constexpr std::uint64_t most = 40;

    static std::string name(int i) { return "L" + std::to_string(i); }

    void trade(std::size_t expected) {
        const auto fills = desk_.jump(100).size();
        const auto open = desk_.lots().size();
        if (fills == expected && open == static_cast<std::size_t>(lots_ - (expected == 1))) return;
        throw std::runtime_error("NOT COMPARED: " + std::to_string(fills) + " fills, "
                                 + std::to_string(open) + " lots");
    }

    bool exits(const char* what, double away) {
        const auto before = work_.asked;
        desk_.start_calculation(100);
        for (int i = closed_; i < lots_; ++i)
            pine::orders::exit(desk_, settings_, {"X" + std::to_string(i), name(i)},
                               {{om::Price::Limit, 100 + away, false, 0, 1},
                                {om::Price::Stop, 100 - away, false, 0, 2}});
        const auto calls = static_cast<std::size_t>(lots_ - closed_);
        if (desk_.exit_count() != calls)
            throw std::runtime_error("NOT COMPARED: " + std::to_string(desk_.exit_count()) + " exits");
        return few(what, work_.asked - before, calls);
    }

    bool few(const char* what, std::uint64_t asked, std::uint64_t calls) const {
        const auto each = asked / calls;
        std::printf("%s %d lots, %s: %llu rows a call, at most %llu\n", each <= most ? "PASS" : "FAIL",
                    lots_, what, static_cast<unsigned long long>(each),
                    static_cast<unsigned long long>(most));
        return each <= most;
    }

    const int lots_;
    int closed_ = 0;
    Settings settings_{1, 1, 1};
    Desk desk_{{1, 1}, [](const auto&, auto, auto younger) { return younger; }};
    TradeWork work_;
};
} // namespace

int main() {
    try {
        const bool few = Grid(100).check();
        const bool many = Grid(400).check();
        return few && many ? 0 : 1;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
