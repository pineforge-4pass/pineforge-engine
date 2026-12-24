#include <pineforge/metrics_fold.hpp>

#include <cstdint>
#include <initializer_list>
#include <iostream>

using namespace pineforge::metrics;

// The largest run-up in percent of an account that falls below zero, as TradingView reports it
// (recorded in 46 accounts; the numbers here are made up). The capital is 3.
int main() {
    struct Look {
        double closed;
        double open = 0;
        bool lot = true;
    };
    const auto check = [](const char* name, std::initializer_list<Look> looks, double cash,
                          double percent) {
        EquityMetricsFold fold;
        EquityExtremes path;
        double low = 3, peak = 3;
        std::int64_t time = 0;
        for (const Look& look : looks) {
            if (look.lot) path.settle(look.closed, look.open, low, peak);
            else path.halt(look.closed, look.open, low, peak);
            fold.fold({time += 60'000, look.closed + look.open, look.open}, 0);
        }
        const auto e = finalize_metrics(fold.first_pass(&path), {3, 1, 1, -5}, {}, {}, {}).equity;
        if (e.max_equity_runup == cash && e.max_equity_runup_pct == percent) return true;
        std::cerr << "FAIL " << name << ": cash " << e.max_equity_runup << " expected " << cash
                  << ", percent " << e.max_equity_runup_pct << " expected " << percent << '\n';
        return false;
    };
    // 2, -1, -2: every lot sets a new low and nothing rises, so the money stays 0. Above zero a
    // new low has no percentage. From -1 to -2 it has: -1 / -1 * 100 = 100%.
    const bool falling = check("falling", {{2}, {-1}, {-2}}, 0, 100);
    // The rise from 3 to 4 is 1 / 4 * 100 = 25%. The larger percentage stays, whichever it is.
    const bool larger_step = check("larger step", {{4}, {-1}, {-2}}, 1, 100);
    const bool larger_rise = check("larger rise", {{4}, {-10}, {-11}}, 1, 25);
    // A low of exactly 0 is no basis.
    const bool from_zero = check("from zero", {{0}, {-2}}, 0, 0);
    // A look at a lot that is still open doesn't lower the low with an open loss. The lot counts
    // when it is booked: from -1 to -3 is 200%.
    const bool open_loss = check("open loss", {{-1}, {-1, -2, false}}, 0, 0);
    const bool booked = check("booked", {{-1}, {-1, -2, false}, {-3}}, 0, 200);
    // Two lots of one order: what the second still loses while the first is booked doesn't count.
    const bool two_lots = check("two lots", {{-1, -2}, {-2, -1}, {-3}}, 0, 100);
    return falling && larger_step && larger_rise && from_zero && open_loss && booked && two_lots
        ? 0 : 1;
}
