#include "entry_amount_fixture.hpp"

#include <iostream>
#include <vector>

namespace {
using namespace entry_amount;

struct Leg {
    const char* id;
    int closed, opened, bar;
};

struct Row {
    const char* name;
    const char* calls;
    std::vector<Leg> fills;
    int position = 0;
};

// Signs are for a buy against a short. The limit's market close has no label.
constexpr Leg held{"held", 0, -2, 0}, close_held{"__close__held", 2, 0, 2};
constexpr Leg offset{"X", 2, 0, 2}, add{"X", 0, 2, 2}, enter{"Y", 0, 2, 2};
constexpr Leg turn{"Y", 2, 2, 2}, second{"Z", 0, 2, 2}, third{"W", 0, 2, 2};
constexpr Leg flatten{"", 2, 0, 3}, flatten_both{"", 4, 0, 3};
constexpr double price = 48, next_open = 51;

const Row rows[] = {
    // Measured on TradingView (2026-12-12): the order closes, the entry opens and the limit closes it at the next open.
    {"order entry close", "XYC", {held, offset, enter, flatten}},
    // Measured on TradingView (2026-12-12): leaving out the close gives the same fills.
    {"order entry", "XY", {held, offset, enter, flatten}},
    // Measured on TradingView (2026-12-12): the entry turns, the order adds and the limit closes both at the next open.
    {"entry order close", "YXC", {held, turn, add, flatten_both}},
    // Measured on TradingView (2026-12-12): the close fills, the order opens and the entry trades nothing.
    {"close order entry", "CXY", {held, close_held, add, flatten}},
    // Measured on TradingView (2026-12-12): the last order still adds before the limit closes both at the next open.
    {"order order order", "XZW", {held, offset, second, third, flatten_both}},
};

class Book final : public Host {
public:
    Book(const Row& row, int side) : Host(Amount::Fixed, true, 1), row_(row), side_(side) {}

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        set_pine_risk_max_intraday_filled_orders(3);
        const bool buy = side_ > 0;
        if (last_bar == 0) strategy_entry("held", !buy, missing, missing, 2);
        if (last_bar == 2) {
            before_ = live_position_size();
            for (const char* call = row_.calls; *call; ++call) {
                switch (*call) {
                case 'C': strategy_close("held"); break;
                case 'Y': strategy_entry("Y", buy, missing, missing, 2); break;
                case 'X': strategy_order("X", buy, 2); break;
                case 'Z': strategy_order("Z", buy, 2); break;
                case 'W': strategy_order("W", buy, 2); break;
                }
            }
        }
        if (last_bar == 4) strategy_entry("later", !buy, missing, missing, 2);
        if (last_bar == 5) strategy_order("again", buy, 2);
    }

    bool check() {
        std::vector<Bar> bars{flat(0, price), flat(1, price), flat(2, price),
                              bar(3, next_open, 53, 47, price), flat(4, price)};
        if (row_.position) bars.push_back(flat(24 * 60, price));
        const bool done = completed(bars);
        const bool ready = done && last_run_status() == 0 && before_ == side_ * held.opened;
        const bool aligned = fills.size() == row_.fills.size();
        bool ok = ready && aligned && live_position_size() == side_ * row_.position;
        if (aligned) {
            for (std::size_t i = 0; i < fills.size(); ++i) {
                const auto& got = fills[i];
                const auto& want = row_.fills[i];
                ok &= got.id == want.id && got.closed == want.closed
                    && got.opened == side_ * want.opened && got.bar == want.bar
                    && got.price == (want.bar == 3 ? next_open : price);
            }
        }
        if (!ok) {
            std::cerr << "FAIL " << row_.name << (side_ > 0 ? " buy" : " sell");
            if (!ready)
                std::cerr << " NOT COMPARED: completed " << done << "/1, status "
                          << last_run_status() << "/0, error '" << last_error() << "'/'', last bar "
                          << last_bar << '/' << bars.size() - 1 << ", held " << before_
                          << '/' << side_ * held.opened;
            if (!aligned)
                std::cerr << " NOT COMPARED: fill counts " << fills.size() << '/' << row_.fills.size();
            std::cerr << " expected (id closed opened bar price)";
            for (const auto& leg : row_.fills)
                std::cerr << " [" << leg.id << ' ' << leg.closed << ' ' << side_ * leg.opened
                          << ' ' << leg.bar << ' ' << (leg.bar == 3 ? next_open : price) << ']';
            std::cerr << " position " << side_ * row_.position << "; got";
            for (const auto& f : fills)
                std::cerr << " [" << f.id << ' ' << f.closed << ' ' << f.opened
                          << ' ' << f.bar << ' ' << f.price << ']';
            std::cerr << " position " << live_position_size() << '\n';
        }
        return ok;
    }

private:
    const Row& row_;
    int side_;
    double before_ = missing;
};
} // namespace

int main() {
    bool ok = true;
    for (int side : {1, -1})
        for (const auto& row : rows) ok &= Book(row, side).check();
    // The next day's order can open after the same day's entry was refused.
    const Row tomorrow{"new day", "XZW", {held, offset, second, third, flatten_both,
                                           {"again", 0, 2, 5}}, 2};
    ok &= Book(tomorrow, 1).check();
    return ok ? 0 : 1;
}
