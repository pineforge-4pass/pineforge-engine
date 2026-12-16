#include "position_tail_retirement_fixture.hpp"

namespace o1w_tail {
void small_differential() {
    const auto bars = feed(40);
    for (const bool side : {true, false}) {
        ScaleOut kept(side), erased(side);
        Work old_work, new_work;
        {
            Retention reference(true);
            CountScope scope(old_work);
            kept.run(bars.data(), static_cast<int>(bars.size()));
        }
        {
            Retention reference(false);
            CountScope scope(new_work);
            erased.run(bars.data(), static_cast<int>(bars.size()));
        }
        equal_outcome(kept, erased);
        check(kept.scaled_while_open == erased.scaled_while_open
              && erased.scaled_while_open >= 40, "scale-out commands changed");
        check(kept.pending_order_count() == erased.pending_order_count(),
              "scale-out left different working orders");
        const auto first = erased.broker_state_hash();
        {
            Retention reference(false);
            erased.run(bars.data(), static_cast<int>(bars.size()));
        }
        equal_outcome(kept, erased);
        check(first == erased.broker_state_hash(), "second run kept a retirement memo or archive");
    }
}

class BookHost : public ps::PineStrategyHost {
public:
    BookHost() {
        ps::PineStrategyConfig config;
        config.initial_capital = 1000000.0;
        config.default_qty_value = 4.0;
        config.pyramiding = 2;
        config.margin_long = config.margin_short = 0.0;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(0.01);
        set_broker_state_hash_recording(true);
    }

    std::vector<std::uint64_t> observations;
    std::uint64_t exit_place(double price, bool limit = false) const {
        std::uint64_t place = 0;
        const auto grid = symbol_grid(syminfo_mintick_, qty_step_);
        const auto prices = grid.prices.grid(grid.tick);
        link_.standing_orders([&](const auto& order) {
            // Rules 1 and 11: the working level is on a tick. Sell limits
            // and buy stops round up; buy limits and sell stops round down.
            const double level = prices.directional(price, limit != order.buy);
            if (order.id == "X" && (limit ? order.limit : order.stop) == level) {
                check(place == 0, "ambiguous exit price");
                place = order.place;
            }
            return true;
        });
        return place;
    }
    void observe_book() {
        BrokerStateHashSink f;
        for (const auto& row : native_events(cursor_)) {
            cursor_ = std::max(cursor_, row.ordinal);
            if (!row.command) continue;
            f.u(row.ordinal); f.u(row.command->index());
        }
        f.d(live_position_size()); f.d(position_avg_price()); f.d(current_equity());
        f.i(trade_count()); f.i(pending_order_count());
        for (int i = 0; i < pending_order_count(); ++i) {
            double stop = missing, limit = missing, trail = missing;
            f.i(pending_order_effective_levels(i, &stop, &limit, &trail));
            f.d(stop); f.d(limit); f.d(trail);
        }
        observations.push_back(f.h);
    }
protected:
    std::uint64_t cursor_ = 0;
};

// A later limit with the same id fills once after the bracket is cancelled.
class SameId final : public BookHost {
public:
    std::uint64_t original = 0;
    void on_source_bar(const Bar& bar) override {
        const int i = pine_bar_index();
        if (i == 0) strategy_entry("E", true, missing, missing, 8.0);
        if (i == 1)
            strategy_exit("X", "E", 150.0, 80.0, missing, missing, missing,
                          100.0, {}, 1.0);
        if (i == 2) {
            original = exit_place(150, true);
            check(original && exit_place(80), "missing initial bracket");
            const auto before = broker_state_hash();
            strategy_cancel("X");
            check(!pending_order_count() && before != broker_state_hash(),
                  "cancellation did not release both prices");
        }
        if (i == 4)
            strategy_exit("X", "E", bar.close + 0.25, missing,
                          missing, missing, missing, 50.0);
        if (i == 6) inspect();
        if (i == 7)
            strategy_exit("X", "E", 150.0, 90.0, missing, missing, missing, 100.0);
        if (i == 8) inspect();
        observe_book();
    }
private:
    void inspect() {
        check(trade_count() == 1 && get_trade(0).exit_id == "X"
              && get_trade(0).qty == 4 && live_position_size() == 4,
              "replacement failed to close exactly half");
        check(!exit_place(80) && !exit_place(150, true), "cancelled bracket returned");
    }
};

// Rules 8 and 9: a later lot can reuse a spent exit id. Withdrawing it
// after the second fill must not change either trade.
class Recycle final : public BookHost {
public:
    std::uint64_t first = 0, second = 0;
    void on_source_bar(const Bar& bar) override {
        const int i = pine_bar_index();
        if (i == 0 || i == 10) strategy_entry("E", true, missing, missing, 8.0);
        if (i == 2 || i == 12) {
            strategy_exit("X", "E", bar.close + 0.25, missing,
                          missing, missing, missing, 50.0);
            (i == 2 ? first : second) = exit_place(bar.close + 0.25, true);
        }
        if (i == 6) check(!pending_order_count() && live_position_size() == 4,
                          "first exit did not settle");
        if (i == 8) strategy_close_all();
        if (i == 18) {
            check(first && second > first && live_position_size() == 4,
                  "recycled bracket never settled on the new opening");
            observe_book();
            const auto before = trade_count();
            strategy_exit_cancel_bracket("X", "E");
            observe_book();
            check(!pending_order_count() && before == trade_count(),
                  "cancelling the spent bracket changed the book");
        }
        if (i == 20) strategy_cancel_all();
        observe_book();
    }
};

// Rules 9, 10, 20 and 21: after the refused turn, the replacement stop
// takes one unit. Later calls cannot spend X again on the remaining short.
class ReissueRevival final : public BookHost {
public:
    ReissueRevival() {
        ps::PineStrategyConfig config;
        config.initial_capital = 10000.0;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100.0;
        config.pyramiding = 0;
        configure_pine_strategy(config);
        set_margin_call_enabled(true);
    }
    bool saw_filled_candidate = false;
    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == 1) {
            strategy_entry("S", false, missing, missing, 80.0);
            // Both stops ask for 1.25% of the original 80 units (rule 10).
            strategy_exit("X", "S", missing, 105.0, missing, missing, missing, 1.25);
        }
        if (i == 2) {
            strategy_entry("L", true);
            strategy_close("S", "Reverse to Long");
        }
        if (i == 4) {
            check(live_position_size() == -80, "declined pair changed the short");
            // 80 * 1.25% = one unit. This buy stop is below the next 102
            // open, so it fills there without flattening the position cycle.
            strategy_exit("X", "S", missing, 101.0, missing, missing, missing, 1.25);
            filled_candidate_ = exit_place(101.0);
            check(filled_candidate_ != 0, "partial stop was not placed");
        }
        if (i == 5) {
            observe_filled_candidate();
            strategy_entry("L", true);
            strategy_close("S", "Reverse to Long");
        }
        if ((i == 6 || i == 7) && live_position_size() < 0.0) {
            check(!exit_place(101), "filled candidate returned");
            strategy_exit("X", "S", missing, 125.0 + i);
            check(!exit_place(105), "older stop replaced the new request");
        }
        if (i == 8) {
            check(!exit_place(105) && !exit_place(101), "old stop returned after margin");
        }
        observe_book();
    }
private:
    std::uint64_t filled_candidate_ = 0;

    void observe_filled_candidate() {
        bool filled = false;
        for (const auto& row : native_events(cursor_)) {
            if (!row.command) continue;
            const auto* event = std::get_if<native_order::ExecutionAppliedEvent>(&*row.command);
            if (event && event->handle().incarnation == filled_candidate_)
                filled = event->terminal && event->closed_units == 1.0
                    && event->opened_units == 0.0 && event->interval_index() == 5
                    && event->cycle_before == event->cycle_after;
        }
        saw_filled_candidate = filled && !exit_place(101) && live_position_size() == -79.0;
        check(saw_filled_candidate, "partial stop did not settle");
    }
};

// Rules 9, 10 and 21: after X takes half the leveraged long, a margin
// cut can wake a sleeping exit but cannot give spent X another claim.
class GlobalLimitRevival final : public BookHost {
public:
    GlobalLimitRevival() {
        ps::PineStrategyConfig config;
        config.initial_capital = 10000.0;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100.0;
        config.pyramiding = 0;
        config.margin_long = 25.0;
        config.margin_short = 100.0;
        configure_pine_strategy(config);
        set_margin_call_enabled(true);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == 0) strategy_entry("L", true, missing, missing, 250.0);
        if (i == 1) {
            strategy_exit("X", "", 110.0, 90.0);
            original_limit_ = exit_place(110, true);
            original_stop_ = exit_place(90);
            check(original_limit_ != 0 && original_stop_ > original_limit_,
                  "global bracket did not place limit then stop");
        }
        if (i == 2) {
            strategy_entry("S", false);
            strategy_close("L", "Declined reversal");
        }
        if (i == 4) {
            check(!exit_place(110, true) && !exit_place(90)
                  && live_position_size() > 0.0 && trade_count() == 0,
                  "declined reversal did not suspend and retire both touched global requests");
            partial_units_ = live_position_size() * 0.5;
            strategy_exit("X", "", 105.0, missing, missing, missing, missing, 50.0);
            filled_limit_ = exit_place(105, true);
            check(filled_limit_ > original_stop_,
                  "global partial reissue used a live predecessor instead of supersession");
        }
        if (i == 5) {
            for (const auto& row : native_events(cursor_)) {
                if (!row.command) continue;
                const auto* applied =
                    std::get_if<native_order::ExecutionAppliedEvent>(&*row.command);
                if (applied && applied->handle().incarnation == filled_limit_) {
                    check(applied->terminal && applied->closed_units == partial_units_
                          && applied->opened_units == 0.0
                          && applied->cycle_before == applied->cycle_after,
                          "global limit did not terminally fill half without ending its cycle");
                    ++partial_fills_;
                }
            }
            check(partial_fills_ == 1 && !exit_place(105, true) && live_position_size() == partial_units_,
                  "global partial fill receipt or remaining long was missing");
        }
        if (i == 6) check(!exit_place(105, true) && live_position_size() == partial_units_,
                          "filled limit returned before the margin move");
        observe_book();
    }
private:
    std::uint64_t original_limit_ = 0, original_stop_ = 0, filled_limit_ = 0;
    double partial_units_ = 0.0;
    int partial_fills_ = 0;
};

std::vector<Bar> global_limit_margin_feed() {
    std::vector<Bar> result;
    const auto add = [&](double open, double high, double low, double close) {
        result.push_back({open, high, low, close, 1.0,
                          start_ms + static_cast<std::int64_t>(result.size()) * 86400000});
    };
    add(100.0, 100.2, 99.8, 100.0); // 0: submit the leveraged long
    add(100.0, 100.2, 99.8, 100.0); // 1: arm global X limit 110 / stop 90
    add(100.0, 100.2, 99.8, 100.0); // 2: submit all-in short / paired long close
    // Rules 6 and 20: the gap refuses the turn. Both prices are crossed
    // while the bracket sleeps. The 89 low stays above margin.
    add(102.0, 111.0, 89.0, 102.0);
    add(102.0, 102.2, 101.8, 102.0); // 4: dormant predecessor; reissue X limit 105 at 50%
    add(102.0, 106.0, 101.8, 105.0); // 5: terminal partial fill, same position cycle
    add(105.0, 105.2, 104.8, 105.0); // 6: receipt-safe sweep before margin
    add(105.0, 105.2, 19.0, 19.0);   // 7: partial margin slice on the remaining long
    add(19.0, 19.2, 18.8, 19.0);
    add(19.0, 19.2, 18.8, 19.0);
    return result;
}

std::vector<Bar> margin_feed() {
    // The V19-D directed path, with a second upward gap at bar 6 to decline
    // the second all-in reversal after the one-unit stop has filled.
    std::vector<Bar> result;
    const auto add = [&](double open, double high, double low, double close) {
        result.push_back({open, high, low, close, 1.0,
                          start_ms + static_cast<std::int64_t>(result.size()) * 86400000});
    };
    add(100.0, 100.2, 99.8, 100.0);
    add(100.0, 100.2, 99.8, 100.0);
    add(100.0, 100.5, 99.7, 100.5);
    add(101.5, 103.0, 100.8, 102.0);
    for (int i = 0; i < 2; ++i) add(102.0, 102.5, 101.5, 102.0);
    add(103.0, 103.5, 102.5, 103.0);
    add(103.0, 103.5, 102.5, 103.0);
    add(103.0, 116.0, 102.8, 115.0);
    add(115.0, 115.5, 114.5, 115.0);
    add(115.0, 115.5, 114.5, 115.0);
    return result;
}

template<class Host>
void paired_books(const std::vector<Bar>& bars, Host& kept, Host& erased,
                  Work& old_work, Work& new_work) {
    {
        Retention reference(true);
        CountScope scope(old_work);
        kept.run(bars.data(), static_cast<int>(bars.size()));
        kept.observe_book();
    }
    {
        Retention reference(false);
        CountScope scope(new_work);
        erased.run(bars.data(), static_cast<int>(bars.size()));
        erased.observe_book();
    }
    equal_outcome(kept, erased);
    check(kept.observations == erased.observations, "book or command outcomes changed");
}

void global_limit_differential() {
    const auto bars = global_limit_margin_feed();
    GlobalLimitRevival kept, erased;
    Work old_work, new_work;
    paired_books(bars, kept, erased, old_work, new_work);
    check(erased.trade_count() > 1, "global half exit was not followed by a margin cut");
    const auto partial = erased.get_trade(0);
    check(partial.exit_id == "X" && partial.exit_bar_index == 5,
          "global half exit did not close first");
    for (int i = 1; i < erased.trade_count(); ++i) {
        const auto& trade = erased.get_trade(i);
        check(trade.entry_incarnation == partial.entry_incarnation
              && trade.exit_id == ps::kMarginCallLabel && trade.exit_bar_index > 5,
              "only margin may cut the same lot after X is spent");
    }
    // expectation corrected: a second X fill -> a surviving long, because
    // rule 21 reviews only remaining claims and X was spent (rules 9 and 10).
    check(erased.live_position_size() > 0.0 && erased.live_position_size() < partial.qty
          && !erased.pending_order_count(),
          "margin did not leave the remaining long free of the retired bracket");
}
} // namespace o1w_tail

int main() {
    try {
        using namespace o1w_tail;
        small_differential();
        const auto bars = feed(6);
        SameId kept, erased;
        Work old_work, new_work;
        paired_books(bars, kept, erased, old_work, new_work);
        check(erased.original && kept.original == erased.original,
              "same-id supersession path was not exercised");
        Recycle old_cycle, new_cycle;
        Work old_cycle_work, new_cycle_work;
        paired_books(bars, old_cycle, new_cycle, old_cycle_work, new_cycle_work);
        check(old_cycle.second && old_cycle.second == new_cycle.second,
              "reopening changed the replacement place");
        ReissueRevival old_margin, new_margin;
        Work old_margin_work, new_margin_work;
        paired_books(margin_feed(), old_margin, new_margin, old_margin_work, new_margin_work);
        check(new_margin.saw_filled_candidate && old_margin.saw_filled_candidate,
              "different-stop revival supersession was not exercised");
        bool margin_closed = false;
        int partial_closes = 0;
        for (int i = 0; i < new_margin.trade_count(); ++i) {
            const auto& trade = new_margin.get_trade(i);
            margin_closed = margin_closed || trade.exit_id == ps::kMarginCallLabel;
            if (trade.exit_id == "X") {
                check(trade.exit_bar_index == 5 && trade.qty == 1.0 && !trade.open_at_end,
                      "superseded stop closed the position after its one-unit fill");
                ++partial_closes;
            }
        }
        check(partial_closes == 1, "partial-stop scenario did not book exactly one X fill");
        check(margin_closed, "revival witness never reached a margin call");
        global_limit_differential();
        std::puts("test_position_tail_retirement: trades, reports, margin and reissue");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "test_position_tail_retirement: %s\n", error.what());
        return 1;
    }
}
