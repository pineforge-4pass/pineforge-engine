#include "l8d_twin_support.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <initializer_list>
#include <string>
#include <vector>

using namespace pineforge;

namespace {
constexpr std::int64_t minute = 60'000;
constexpr std::int64_t day = 1'609'718'400'000; // 2021-01-04 UTC
constexpr std::int64_t next_leg = day + 16 * 60 * minute;
constexpr std::int64_t first_print = next_leg + 123;

enum class Mode { Bars, Magnifier, OnFill, OnClose, HistoryTicks, Stream };
struct Book {
    bool fixed = false, long_seed = false, turn = true, return_order = true, limit = true;
    double stop_units = l8d_test::missing, fee = 0;
    int slip = 0, pyramiding = 1;
    Mode mode = Mode::Bars;
    bool foreign_stop = false, cancel_stop = false, early_stop = false, two_lots = false;
};

struct Fill {
    const char* id;
    double closed, opened, price; // Closed units are absolute; opened units carry their sign.
};

class GapBook final : public source::PineStrategyHost {
public:
    explicit GapBook(Book book) : book_(book) {
        // The lot stays three contracts after a small commission or two ticks of slippage.
        auto config = l8d_test::fixed_config(35'000, 3, book.pyramiding, book.mode == Mode::OnClose,
                                              book.mode == Mode::OnFill);
        if (!book.fixed) {
            config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
            config.default_qty_value = 10;
        }
        config.slippage = book.slip;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_CONTRACT);
        config.commission_value = book.fee;
        config.close_entries_rule_any = book.two_lots;
        config.calc_on_every_history_tick = book.mode == Mode::HistoryTicks;
        config.varip_storage = source::PineVaripStorage::OutsideStore;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar& bar) override {
        // Every historical calculation is confirmed. Only the scheduler's
        // closing point leaves the turn waiting for the next open.
        if (book_.mode == Mode::HistoryTicks && !scheduler_.is_last_tick()) return;
        // The middle bar lets a fill recalculation finish before the signal.
        if (bar.timestamp == first && !seed_sent_) {
            seed_sent_ = true;
            strategy_entry("seed", book_.long_seed);
        }
        const double absent = l8d_test::missing;
        if (bar.timestamp == first + 15 * minute) {
            if (book_.early_stop) strategy_exit("cover", "seed", absent, 110);
            if (book_.two_lots) strategy_entry("second", false, absent, absent, 1);
        }
        if (bar.timestamp != decision || signal_sent_) return;
        signal_sent_ = true;
        at_decision = live_position_size();
        if (book_.turn) {
            strategy_entry("turn", !book_.long_seed, absent, absent, book_.two_lots ? 3 : absent);
            if (book_.return_order) strategy_entry("seed", book_.long_seed);
        }
        if (book_.early_stop) return;
        const double limit = book_.limit ? (book_.long_seed ? 130 : 80) : absent;
        strategy_exit("cover", book_.foreign_stop ? "unfilled" : "seed", limit,
                      book_.long_seed ? 90 : 110, absent, absent, absent, 100, "", book_.stop_units);
        if (book_.cancel_stop) strategy_cancel("cover");
    }

    static constexpr auto first = day + 9 * 60 * minute;
    static constexpr auto decision = first + 30 * minute;
    double at_decision = l8d_test::missing;
    std::vector<native_order::ExecutionAppliedEvent> fills;

private:
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext& context) override {
        const bool at_gap = book_.mode == Mode::Stream
            ? event.cursor.point.source_price_time_ms == first_print
            : context.script_bar_open_ms == next_leg;
        if (at_gap) fills.push_back(event);
    }

    Book book_;
    bool seed_sent_ = false, signal_sent_ = false;
};

struct Lot {
    const char* entry;
    const char* exit;
    bool long_side;
    double units, entry_price, exit_price;
};

bool check(const char* name, Book setup, double open, double final_position,
           std::initializer_list<Fill> fills, std::initializer_list<Lot> lots) try {
    SymInfo symbol;
    symbol.type = "futures";
    symbol.pointvalue = 10;
    symbol.mintick = symbol.qty_step = 1;
    symbol.session = "1600-0200,0900-0945";
    const std::vector<Bar> bars = {
        l8d_test::point(100, GapBook::first),
        l8d_test::point(100, GapBook::first + 15 * minute),
        l8d_test::point(100, GapBook::decision),
        {open, open + 2, open - 2, open + 1, 1, next_leg},
        l8d_test::point(open + 1, next_leg + 15 * minute),
    };
    GapBook book(setup);
    bool delivered = true;
    if (setup.mode == Mode::Stream) {
        book.set_syminfo_session(symbol.session);
        book.set_syminfo_pointvalue(symbol.pointvalue);
        book.set_syminfo_mintick(symbol.mintick);
        book.set_syminfo_metadata("qty_step", 1);
        delivered = book.stream_begin(bars.data(), 3, "15", "15")
            && book.stream_push_tick({first_print, 1, open, 1})
            && book.stream_end(false);
    } else if (setup.mode == Mode::Magnifier) {
        std::vector<Bar> minutes;
        for (const auto& bar : bars) {
            for (int i = 0; i < 15; ++i)
                minutes.push_back(l8d_test::point(i ? bar.close : bar.open, bar.timestamp + i * minute));
        }
        book.run(minutes.data(), static_cast<int>(minutes.size()), "1", "15", {}, symbol, nullptr, true);
        const auto* spec = book.native_state().spec;
        delivered = spec && spec->intrabar.lower();
    } else {
        book.run(bars.data(), static_cast<int>(bars.size()), "15", "15", {}, symbol);
    }
    const double seed = setup.two_lots ? -4 : setup.long_seed ? 3 : -3;
    if (!delivered || !book.last_error().empty() || book.at_decision != seed) {
        std::fprintf(stderr, "%s: NOT COMPARED: delivered %d expected 1; error '%s' expected ''; "
                     "decision position %g expected %g\n", name, int(delivered), book.last_error().c_str(),
                     book.at_decision, seed);
        return false;
    }
    const double position = book.physical_position().signed_units;
    if (position != final_position
        || book.fills.size() != fills.size() || book.trade_count() != static_cast<int>(lots.size())) {
        std::fprintf(stderr, "%s: FAIL position %g expected %g; fills %zu expected %zu; "
                     "closed trades %d expected %zu; details NOT COMPARED\n", name,
                     position, final_position,
                     book.fills.size(), fills.size(), book.trade_count(), lots.size());
        return false;
    }
    std::size_t i = 0;
    for (const auto& want : fills) {
        const auto& got = book.fills[i];
        // A live fill takes the print's time and has no modeled phase.
        const bool at_open = setup.mode == Mode::Stream
            ? got.effective_time_ms() == first_print && got.cursor.point.path_phase == NativePathPhase::None
                && got.cursor.point.provenance == NativePriceProvenance::ObservedPrint
            : got.cursor.point.path_phase == NativePathPhase::Open;
        const double ticket = (want.closed + std::abs(want.opened)) * setup.fee;
        if (!at_open || got.request().label != want.id || got.closed_units != want.closed
            || got.opened_units != want.opened || got.resolved_price != want.price || got.current_ticket != ticket) {
            std::fprintf(stderr, "%s: FAIL fill %zu: %s closed %g opened %g at %g fee %g (at open: %d); "
                         "expected %s closed %g opened %g at open %g fee %g\n", name, i, got.request().label.c_str(),
                         got.closed_units, got.opened_units, got.resolved_price, got.current_ticket, int(at_open),
                         want.id, want.closed, want.opened, want.price, ticket);
            return false;
        }
        ++i;
    }
    int j = 0;
    for (const auto& want : lots) {
        const auto& got = book.get_trade(j);
        if (got.entry_id != want.entry || got.exit_id != want.exit || got.is_long != want.long_side
            || got.qty != want.units || got.exit_price != want.exit_price || got.entry_price != want.entry_price
            || got.commission != 2 * want.units * setup.fee) {
            std::fprintf(stderr, "%s: FAIL trade %d: %s/%s qty %g long %d, %g to %g fee %g; "
                         "expected %s/%s qty %g long %d, %g to %g fee %g\n", name, j,
                         got.entry_id.c_str(), got.exit_id.c_str(), got.qty, int(got.is_long),
                         got.entry_price, got.exit_price, got.commission, want.entry, want.exit, want.units,
                         int(want.long_side), want.entry_price, want.exit_price, 2 * want.units * setup.fee);
            return false;
        }
        ++j;
    }
    std::printf("%s: PASS (%zu opening fills, %zu closed trades, final position %g)\n",
                name, book.fills.size(), lots.size(), position);
    return true;
} catch (const std::exception& error) {
    std::fprintf(stderr, "%s: NOT COMPARED: exception '%s'; expected a completed run\n", name, error.what());
    return false;
}
} // namespace

int main() {
    int failures = 0;
    // 10% of 35,000 / (100 * 10), floored, is 3. Buy 6, buy 3, sell 6: flat.
    const std::initializer_list<Fill> pair{{"turn",3,3,120},{"cover",0,3,120},{"seed",6,0,120}};
    const std::initializer_list<Lot> flat{{"seed","turn",false,3,100,120},
        {"turn","seed",true,3,120,120},{"cover","seed",true,3,120,120}};
    Book b;
    failures += !check("percent pair", b, 120, 0, pair, flat);
    // Fixed 3, stop only: identical three transactions, without a limit sibling.
    b.fixed = true; b.limit = false;
    failures += !check("fixed pair", b, 120, 0, pair, flat);
    // One cash unit per contract: the three fills pay 6, 3 and 6 respectively.
    b = {}; b.fee = 1;
    failures += !check("commission", b, 120, 0, pair, flat);
    // Both buys slip up 2, the sell slips down 2. The original short sold at 98.
    b = {}; b.slip = 2;
    failures += !check("slippage", b, 120, 0, {{"turn",3,3,122},{"cover",0,3,122},{"seed",6,0,118}},
               {{"seed","turn",false,3,98,122},{"turn","seed",true,3,122,118},
                {"cover","seed",true,3,122,118}});
    // expectation corrected: TradingView fills only the reversal when no opposite entry is queued.
    b = {}; b.long_seed = true; b.return_order = false; b.limit = false;
    failures += !check("downward gap", b, 80, -3, {{"turn",3,-3,80}},
               {{"seed","turn",true,3,100,80}});
    // The return opens six under the covered name. Its stop joins the
    // round behind the sales already collected for the original lot.
    // expectation corrected: 0 -> -6, because both stops trade their
    // collected units: 3 + 6 - 6 - 3 - 6.
    b.return_order = true; b.pyramiding = 2;
    failures += !check("downward gap with return", b, 80, -6,
               {{"seed",0,6,80},{"turn",6,0,80},{"cover",3,0,80},{"cover",0,-6,80}},
               // Derived, not measured: the turn takes the oldest three and half the new six.
               {{"seed","turn",true,3,100,80},{"seed","turn",true,3,80,80},{"seed","cover",true,3,80,80}});
    // expectation corrected: TradingView fills only the reversal when no opposite entry is queued.
    b = {}; b.return_order = false; b.early_stop = true; b.slip = 2;
    failures += !check("carried stop", b, 120, 3, {{"turn",3,3,122}},
               {{"seed","turn",false,3,98,122}});
    // expectation corrected: TradingView fills only the reversal when no opposite entry is queued.
    b = {}; b.two_lots = b.fixed = true; b.pyramiding = 2; b.return_order = false;
    failures += !check("selected lot", b, 120, 3, {{"turn",4,3,120}},
               {{"seed","turn",false,3,100,120},{"second","turn",false,1,100,120}});
    // Only 1 of the 3 short units was reserved. The sell of 6 closes 4 and opens 2.
    b = {}; b.stop_units = 1;
    failures += !check("partial reservation", b, 120, -2, {{"turn",3,3,120},{"cover",0,1,120},{"seed",4,-2,120}},
               {{"seed","turn",false,3,100,120},{"turn","seed",true,3,120,120},
                {"cover","seed",true,1,120,120}});
    // The high is 111, but at the first print of 109 the stop at 110 has not triggered.
    b = {};
    failures += !check("intrabar touch", b, 109, -3, {{"turn",3,3,109},{"seed",3,-3,109}},
               {{"seed","turn",false,3,100,109},{"turn","seed",true,3,109,109}});
    // Only the stop: its three buys cover the three held units at the open.
    b.turn = false;
    failures += !check("stop alone", b, 120, 0, {{"cover",3,0,120}}, {{"seed","cover",false,3,100,120}});
    // The reversal has exactly two fill legs at 120: cover 3 and open 3, both under "turn".
    // They share one applied event. A separate stop transaction would leave +6.
    b = {}; b.return_order = false;
    failures += !check("reversal alone", b, 120, 3, {{"turn",3,3,120}}, {{"seed","turn",false,3,100,120}});
    // Neither a stop of an unfilled entry nor a cancelled stop buys on the gap.
    b = {}; b.return_order = false; b.foreign_stop = true;
    failures += !check("unfilled owner", b, 120, 3, {{"turn",3,3,120}}, {{"seed","turn",false,3,100,120}});
    b.foreign_stop = false; b.cancel_stop = true;
    failures += !check("cancelled stop", b, 120, 3, {{"turn",3,3,120}}, {{"seed","turn",false,3,100,120}});
    // The ordinary close pass has already reversed at 100. No market or stop remains at 120.
    b = {}; b.mode = Mode::OnClose; b.return_order = false;
    failures += !check("previous close", b, 120, 3, {}, {{"seed","turn",false,3,100,100}});
    for (auto mode : {Mode::Magnifier, Mode::OnFill, Mode::HistoryTicks, Mode::Stream}) {
        b = {}; b.mode = mode;
        const char* name = mode == Mode::Magnifier ? "magnifier" : mode == Mode::OnFill ? "fill recalculation"
            : mode == Mode::HistoryTicks ? "history ticks" : "first stream tick";
        // Kept at the earlier value: no TradingView reading yet.
        // PROBE P-LL-gap-pair: On history ticks and the first stream print,
        // do turn, cover and seed trade in that order and leave the book flat?
        failures += !check(name, b, 120, 0, pair, flat);
        // expectation corrected: TradingView fills only the reversal when no opposite entry is queued.
        b.return_order = false;
        const std::string alone = std::string(name) + " reversal alone";
        // Kept at the earlier value: no TradingView reading yet.
        // PROBE P-LL-gap-turn: On history ticks and the first stream print,
        // does the reversal alone leave three long units?
        failures += !check(alone.c_str(), b, 120, 3, {{"turn",3,3,120}}, {{"seed","turn",false,3,100,120}});
    }
    if (failures) std::fprintf(stderr, "%d gap stop row(s) failed\n", failures);
    return failures != 0;
}
