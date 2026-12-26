// SPDX-License-Identifier: Apache-2.0
// "A limit that waits for a new bar fills at its own level at the bar's first state, or at the open if
// the bar opens beyond it" (docs/pages/streaming.md), as on TradingView. The first
// trade opens the bar. Its first state comes with the first marker that matches, or with the bar's end
// where a script that calculates at every tick gets no markers.
// The prices are made up.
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

// Prices are ticks from 100 toward the limit, which waits at 4. It is sent at the last close of the
// history. The history ends at 0.
constexpr int level = 4;

enum class Waits { Entry, Exit, Bracket }; // an entry; the exit of a lot that is held; the exit of a lot that opens with the bar

struct Trade {
    int ticks;
    bool marked; // a marker comes behind it
};
struct Row {
    const char* name;
    std::vector<Trade> trades;
    int booked;
    bool marks = true; // the feed sends markers; without them the script calculates at every tick
};

const std::vector<Row> rows = {
    {"the first marker comes with the second trade", {{0, false}, {7, true}}, level},
    {"the price has come back by the first marker", {{0, false}, {7, false}, {1, true}}, level},
    {"the bar's end is its first state", {{0, false}, {7, false}, {1, false}}, level, false},
    // The opening has a marker of its own, so the limit has waited through a state of the bar.
    {"a marker behind the first trade", {{0, true}, {7, true}}, level},
    {"the bar opens beyond it", {{6, false}, {7, true}}, 6},
};

struct Live final : source::PineStrategyHost {
    const Row& row;
    const Waits waits;
    const int way; // 1 if the limit lies above the price
    std::int64_t stamp = 2 * minute;
    std::uint64_t sequence = 0;

    Live(const Row& scene, Waits what, int direction) : row(scene), waits(what), way(direction) {
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000;
        configure_pine_strategy(config);
        set_syminfo_pointvalue(1);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
    }

    double price(int ticks) const { return 100 + way * ticks; }

    void on_source_bar(const Bar&) override {
        if (stream_is_realtime()) return;
        if (pine_bar_index() == 0 && waits == Waits::Exit) strategy_order("lot", way > 0, 1);
        if (pine_bar_index() != 1) return;
        if (waits == Waits::Entry) return strategy_entry("limit", way < 0, price(level), none, 1);
        if (waits == Waits::Exit) return strategy_exit("limit", "lot", price(level), none);
        strategy_order("lot", way > 0, 1);
        strategy_exit("limit", "lot", none, none, none, none, none, none, {}, none, {}, /*profit_ticks=*/level);
    }

    void check(bool ok, const char* step) const {
        if (!ok) throw std::runtime_error(std::string(step) + ": " + last_error());
    }

    // The price at which the limit has traded, or none.
    double booked() const {
        if (waits == Waits::Entry) return signed_position_size() ? physical_position().average_price : none;
        return trade_count() == 1 ? get_trade(0).exit_price : none;
    }

    double play() {
        const Bar history[] = {{100, 100, 100, 100, 1, 0}, {100, 100, 100, 100, 1, minute}};
        check(stream_begin(history, 2, "1", "1"), "begin");
        if (row.marks) check(stream_push_calculation(price(1), stamp), "the first marker");
        for (const auto& trade : row.trades) {
            check(stream_push_tick({++stamp, ++sequence, price(trade.ticks), 1}), "trade");
            if (trade.marked) check(stream_push_calculation(price(trade.ticks), stamp), "marker");
        }
        check(stream_advance_time(3 * minute), "the end of the bar");
        const double at = booked();
        check(stream_end(false), "end");
        return at;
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
    for (const int way : {1, -1})
        for (const auto waits : {Waits::Entry, Waits::Exit, Waits::Bracket})
            for (const auto& row : rows) {
                // The exit of a lot that opens with the bar lies as far from that price as it was told.
                if (waits == Waits::Bracket && row.booked != level) continue;
                const auto name = std::string(waits == Waits::Entry ? "an entry" : waits == Waits::Exit ? "an exit" : "the exit of a new lot")
                    + (way > 0 ? " above the price, " : " below the price, ") + row.name;
                try {
                    Live live(row, waits, way);
                    const double got = live.play(), want = live.price(row.booked);
                    if (got == want) continue;
                    std::cerr << "FAIL " << name << ": the limit at " << live.price(level) << " trades at " << got
                              << ", expected " << want << '\n';
                } catch (const std::exception& error) {
                    std::cerr << "NOT COMPARED " << name << ": " << error.what() << '\n';
                }
                ok = false;
            }
    return ok ? 0 : 1;
}
