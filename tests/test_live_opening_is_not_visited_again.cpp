// SPDX-License-Identifier: Apache-2.0
// An end of a live bar that is only its opening is not visited again: the orders have seen it. At the
// bar's first state behind the opening only an end that lies away from it is new, so the way goes from
// the opening to the new end and on to the last price (docs/order-machine.md, rule 13). As on
// TradingView: a limit that lies between the opening and the new end isn't filled by a way back to the
// opening. The stop of a lot that opens on the way is born on the way like such a limit, so the same
// holds for it (derived). The prices here are made up.
#include <pineforge/checked_settings.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t minute = 60'000;

// Prices are ticks from 100, where the history ends, in favour of the lot. At the last close an entry is
// sent with its stop at 3. Its exit has a stop 4 ticks behind the price at which the lot opens. So a way
// back to the opening would end the lot in the moment in which it opens. With a limit at 4 the entry
// waits, once its stop is reached, until the price comes back, and a way back would fill it.
constexpr int entry_stop = 3, loss = 4;

struct Trade {
    int ticks;
    bool marked; // a marker comes behind it
};
struct Row {
    const char* name;
    std::vector<Trade> trades;
    double opens;         // the lot, at this price, or no lot opens in the bar
    double closes = none; // and here it ends in the same bar, or it is held
    bool marks = true;    // the feed sends markers; without them the script calculates at every tick
    double limit = none;  // of the entry
};

const std::vector<Row> rows = {
    {"the bar has gone one way", {{0, false}, {5, true}}, 5},
    {"the bar has opened with a gap", {{2, false}, {6, true}}, 6},
    {"the price has come back a little", {{0, false}, {5, false}, {3, true}}, 5},
    {"the bar's end is its first state", {{0, false}, {5, false}, {4, false}}, 5, none, false},
    {"a limit inside waits", {{0, false}, {5, true}}, none, none, true, 4},
    {"a limit inside, and a trade comes back to it", {{0, false}, {5, true}, {3, true}}, 4, none, true, 4},
    // A trade that comes back to the opening ends the lot there.
    {"a trade comes back to the opening", {{2, false}, {6, true}, {2, true}}, 6, 2},
    // The opening has a marker of its own, so the next state compares with it.
    {"a marker behind the first trade", {{0, true}, {5, true}}, 5},
    // Both ends are new. The one farther from the last close comes first.
    {"the bar has gone both ways, the lot's first", {{0, false}, {5, false}, {-2, false}, {2, true}}, 5, -2},
    {"the bar has gone both ways, the other first", {{0, false}, {-6, false}, {5, true}}, 5},
};

struct Live final : source::PineStrategyHost {
    const Row& row;
    const int side; // of the lot, 1 for a long
    std::int64_t stamp = 2 * minute;
    std::uint64_t sequence = 0;

    Live(const Row& scene, int direction) : row(scene), side(direction) {
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000;
        configure_pine_strategy(config);
        set_syminfo_pointvalue(1);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
    }

    double price(double ticks) const { return 100 + side * ticks; }

    void on_source_bar(const Bar&) override {
        if (stream_is_realtime() || pine_bar_index() != 1) return;
        strategy_entry("lot", side > 0, price(row.limit), price(entry_stop), 1);
        strategy_exit("guard", "lot", none, none, none, none, none, none, {}, none, {}, /*profit_ticks=*/none,
                      /*loss_ticks=*/loss);
    }

    void check(bool ok, const char* step) const {
        if (!ok) throw std::runtime_error(std::string(step) + ": " + last_error());
    }

    bool play(const std::string& name) {
        const Bar history[] = {{100, 100, 100, 100, 1, 0}, {100, 100, 100, 100, 1, minute}};
        check(stream_begin(history, 2, "1", "1"), "begin");
        if (row.marks) check(stream_push_calculation(price(1), stamp), "the first marker");
        for (const auto& trade : row.trades) {
            check(stream_push_tick({++stamp, ++sequence, price(trade.ticks), 1}), "trade");
            if (trade.marked) check(stream_push_calculation(price(trade.ticks), stamp), "marker");
        }
        check(stream_advance_time(3 * minute), "the end of the bar");
        const bool closed = trade_count() == 1;
        const double opened = closed ? get_trade(0).entry_price
            : signed_position_size() ? physical_position().average_price : none;
        const double ended = closed ? get_trade(0).exit_price : none;
        check(stream_end(false), "end");
        const double opens = price(row.opens), closes = price(row.closes);
        const auto same = [](double a, double b) { return a == b || (std::isnan(a) && std::isnan(b)); };
        if (same(opened, opens) && same(ended, closes)) return true;
        // nan: no lot has opened, or it is held
        std::cerr << "FAIL " << name << ": the lot opens at " << opened << " and ends at " << ended << ", expected "
                  << opens << " and " << closes << '\n';
        return false;
    }
};
} // namespace

extern "C" std::uint32_t strategy_capabilities_api_version() { return PF_CAPABILITIES_API_VERSION; }

extern "C" int strategy_capabilities_receipt(pf_strategy_t strategy, char* json, size_t capacity,
                                             size_t* required, char* error, size_t error_size) {
    return pineforge::checked_settings::boundary(error, error_size, [&] {
        const auto* live = dynamic_cast<Live*>(static_cast<pineforge::BacktestEngine*>(strategy));
        const std::string every_tick = live && !live->row.marks ? "true" : "false";
        pineforge::checked_settings::receipt(
            "{\"version\":1,\"declarations\":{\"calc_on_every_tick\":" + every_tick
                + ",\"currency\":\"currency.NONE\"},\"unresolved\":[]}",
            json, capacity, required);
    });
}

int main() {
    bool ok = true;
    for (const int side : {1, -1})
        for (const auto& row : rows) {
            const auto name = std::string(side > 0 ? "long, " : "short, ") + row.name;
            try {
                Live live(row, side);
                ok &= live.play(name);
            } catch (const std::exception& error) {
                std::cerr << "NOT COMPARED " << name << ": " << error.what() << '\n';
                ok = false;
            }
        }
    return ok ? 0 : 1;
}
