// Every row was recorded on TradingView in December 2026, on both sides:
// a stop entry is judged once, at its call, and fills when the bar reaches
// its level, also after another position opened and closed on that bar.
#include "entry_amount_fixture.hpp"

#include <iostream>

namespace {
using namespace entry_amount;

struct Expected {
    const char* id;
    int bar;
    double price, opened, closed;
};

class Stops final : public Host {
public:
    Stops(int row, bool buy, bool far_first, bool carry)
        : Host(Amount::Fixed, false, 1, 0), row(row), buy(buy),
          far_first(far_first), carry(carry) {
        set_syminfo_string("tickerid", "AAA:XXX");
    }

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        positions.push_back(live_position_size());
        if (row == 6) {
            const auto place = [&](bool far) {
                strategy_entry(far ? "Far" : "Near", buy, missing, far ? farther : stop, 1);
            };
            if (last_bar == (carry ? 1 : 2)) place(far_first);
            if (last_bar == 2) place(!far_first);
            return;
        }
        if (last_bar == 2 && row <= 2) strategy_entry("Stop", buy, missing, stop, 1);
        if (last_bar == (row == 4 ? 0 : 2)) strategy_entry("Seed", buy, missing, missing, 1);
        if (last_bar != 2) return;
        strategy_exit("X", "Seed", missing, protect);
        if (row == 3 || row == 4) strategy_entry("Stop", buy, missing, stop, 1);
        if (row == 5) strategy_order("Stop", buy, 1, missing, stop);
    }

    const int row;
    const bool buy, far_first, carry;
    const double side = buy ? 1 : -1;
    const double stop = 100 + side * 2, protect = 100 - side * 2, farther = 100 + side * 5;
    std::vector<double> positions;
};

bool check(int row, bool buy, bool far_first = false, bool carry = false, bool split = false) {
    Stops host(row, buy, far_first, carry);
    const double side = host.side;
    // On bar 3 the nearer extreme comes first. Bar 4 crosses both levels
    // again so a refused call cannot pass by simply resting for a bar.
    const bool high_first = (row == 2) == buy;
    const double reach = split ? 4 : 6;
    const Bar path = row == 6 ? bar(3, 100, 100 + reach, 100 - reach, 100)
        : high_first ? bar(3, 100, 103, 94, 100) : bar(3, 100, 106, 97, 100);
    const auto label = "R" + std::to_string(row) + (buy ? " long" : " short")
        + (row != 6 ? "" : far_first ? " far first" : " near first")
        + (carry ? " carried" : "") + (split ? " split" : "");
    if (!host.completed({flat(0, 100), flat(1, 100), flat(2, 100), path, bar(4, 100, 106, 94, 100)})
        || host.positions.size() != 5) {
        std::cerr << "NOT COMPARED " << label << ": expected 5 completed bars, got "
                  << host.positions.size() << ", last bar " << host.last_bar
                  << ", error '" << host.last_error() << "'\n";
        return false;
    }

    std::vector<Expected> expected;
    const double end = row == 3 || row == 4 ? 0 : row == 6 ? 2 * side : side;
    const double held = row == 4 ? side : 0;
    const std::vector<double> positions{0, held, held, split ? side : end, end};
    if (row == 6) {
        expected = {{"Near", 3, host.stop, side, 0}, {"Far", split ? 4 : 3, host.farther, side, 0}};
    } else {
        expected.push_back({"Seed", row == 4 ? 1 : 3, 100, side, 0});
        const Expected stop{"Stop", 3, host.stop, side, 0};
        if (row == 2) expected.push_back(stop);
        expected.push_back({"X", 3, host.protect, 0, 1});
        if (row == 1 || row == 5) expected.push_back(stop);
    }
    const bool right_trade = row == 6 ? host.trade_count() == 0
        : host.trade_count() == 1 && host.get_trade(0).entry_id == "Seed"
            && host.get_trade(0).exit_id == "X";
    bool ok = right_trade && host.positions == positions && host.fills.size() == expected.size();
    for (std::size_t i = 0; i < expected.size() && i < host.fills.size(); ++i) {
        const auto& f = host.fills[i];
        const auto& e = expected[i];
        ok &= f.id == e.id && f.bar == e.bar && f.price == e.price
            && f.opened == e.opened && f.closed == e.closed;
    }
    if (!ok) {
        const auto show = [](const auto& fills, const auto& sizes) {
            for (const auto& f : fills)
                std::cerr << ' ' << f.id << '[' << f.bar << "]@" << f.price
                          << " open=" << f.opened << " close=" << f.closed;
            std::cerr << " positions:";
            for (double size : sizes) std::cerr << ' ' << size;
        };
        std::cerr << "FAIL " << label << " expected " << (row == 6 ? "no trades" : "Seed>X");
        show(expected, positions);
        std::cerr << " got " << host.trade_count() << " trades";
        for (int i = 0; i < host.trade_count(); ++i)
            std::cerr << ' ' << host.get_trade(i).entry_id << '>' << host.get_trade(i).exit_id;
        show(host.fills, host.positions);
        std::cerr << '\n';
    }
    return ok;
}
} // namespace

int main() {
    bool ok = true;
    for (bool buy : {true, false}) {
        for (int row = 1; row <= 5; ++row) ok &= check(row, buy);
        for (bool far_first : {false, true})
            for (bool carry : {false, true})
                for (bool split : {false, true}) ok &= check(6, buy, far_first, carry, split);
    }
    return ok ? 0 : 1;
}
