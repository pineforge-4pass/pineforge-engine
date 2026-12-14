#include "entry_amount_fixture.hpp"

#include <cmath>
#include <iostream>
#include <vector>

namespace {
using namespace entry_amount;

struct Collision final : Host {
    Collision(double seed, double order, double price)
        : Host(Amount::Fixed), held(seed), incoming(order), level(price) {}

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar == 0) strategy_entry("held", held > 0, missing, missing, std::abs(held));
        if (last_bar == 1) {
            // Give the limit the older queue place. Both legs use exactly the same tick.
            strategy_exit("limit", "held", level, missing);
            strategy_entry("stop", incoming > 0, missing, level, std::abs(incoming));
        }
    }

    double held, incoming, level;
};

struct Execution {
    const char* label;
    double closed, opened;
};

bool check(double held, double incoming, double level, Bar touch,
           const std::vector<Execution>& expected, const char* closer) {
    Collision host(held, incoming, level);
    const bool done = host.completed({flat(0, 100), flat(1, 100), touch});
    const auto& fills = host.fills;
    // Derived from recorded rules 4, 13, 15, 16 (order model v5); reading pending
    if (!done || fills.size() != expected.size() + 1 || host.trade_count() != 1) {
        std::cerr << "NOT COMPARED held " << held << " stop " << incoming << '@' << level
                  << ": completed " << done << "/1 error '" << host.last_error() << "'/'' last bar "
                  << host.last_bar << "/2 fills " << fills.size() << '/' << expected.size() + 1
                  << " closed trades " << host.trade_count() << "/1\n";
        return false;
    }
    // Derived from recorded rules 3, 13, 16 (order model v5); reading pending
    const auto& seed = fills.front();
    if (seed.id != "held" || seed.bar != 1 || seed.price != 100 || seed.opened != held) {
        std::cerr << "NOT COMPARED seed " << seed.id << ' ' << seed.opened << " at "
                  << seed.bar << '@' << seed.price << " expected held " << held << " at 1@100\n";
        return false;
    }
    // The final position alone cannot distinguish the two possible orders of an add and exit.
    // Derived from recorded rules 1, 13, 15, 16 (order model v5); reading pending
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto& a = fills[i + 1];
        const auto& e = expected[i];
        if (a.id != e.label || a.bar != 2 || a.price != level
            || a.closed != e.closed || a.opened != e.opened) {
            std::cerr << "FAIL fill " << i + 1 << ": " << a.id << ' ' << a.bar << '@' << a.price
                      << " closed/opened " << a.closed << '/' << a.opened << " expected "
                      << e.label << " 2@" << level << " closed/opened " << e.closed << '/' << e.opened << '\n';
            return false;
        }
    }
    // Derived from recorded rules 9, 13, 15, 16 (order model v5); reading pending
    const auto trade = host.get_trade(0);
    if (trade.entry_id != "held" || trade.qty != std::abs(held) || trade.exit_id != closer
        || trade.exit_bar_index != 2 || trade.exit_price != level || host.live_position_size() != incoming) {
        std::cerr << "FAIL " << trade.entry_id << " -> " << trade.exit_id << " qty " << trade.qty
                  << " at " << trade.exit_bar_index << '@' << trade.exit_price << " position "
                  << host.live_position_size() << " expected held -> " << closer << " qty "
                  << std::abs(held) << " at 2@" << level << " position " << incoming << '\n';
        return false;
    }
    return true;
}
} // namespace

int main() {
    // Derived from recorded rules 1, 4, 13, 15, 16 (order model v5); reading pending
    // A sell stop precedes even a buy limit; buy-first applies within a collection.
    bool ok = check(-3, -2, 95, bar(2, 100, 101, 94, 96),
                    {{"stop", 0, -2}, {"limit", 3, 0}}, "limit");
    // Derived from recorded rules 1, 4, 13, 15, 16 (order model v5); reading pending
    ok &= check(3, 2, 105, bar(2, 100, 106, 99, 104),
                {{"stop", 0, 2}, {"limit", 3, 0}}, "limit");
    // Derived from recorded rules 4, 9, 13, 15, 16 (order model v5); reading pending
    // At an equal open the reversing stop consumes the lot before the limit is collected.
    ok &= check(3, -2, 100, flat(2, 100), {{"stop", 3, -2}}, "stop");
    return ok ? 0 : 1;
}
