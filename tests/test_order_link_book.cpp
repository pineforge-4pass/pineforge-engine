#include "../src/source/order_link_run.hpp"
#include "../src/report_replay.hpp"

#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace pineforge::source {

struct OrderLinkTest {
    static auto& run(OrderLink& link) {
        link.begin();
        return *link.run_;
    }
};

} // namespace pineforge::source

namespace {
using namespace pineforge;
using RunRef = decltype(source::OrderLinkTest::run(std::declval<source::OrderLink&>()));
using Note = std::remove_reference_t<RunRef>::Note;
using execution::CloseCause;
using Call = pine::orders::Sender;
using order_machine::Side;

struct Fill : std::remove_reference_t<RunRef>::Child {
    Fill() = default;
    Fill(Call sender, Side side, order_machine::Steps units, double price,
         std::vector<order_machine::Taken> taken, order_machine::Steps opened = 0,
         order_machine::Ticket lot = 0)
        : Child{{{}, side, units, price, std::move(taken), opened, lot}, sender} {}
};

struct Host final : source::PineStrategyHost {
    Host(CommissionType type, double fee, double step) {
        syminfo_.tickerid = "paper:spindle";
        syminfo_.pointvalue = 1;
        syminfo_.mintick = syminfo_mintick_ = 0.25;
        syminfo_.qty_step = qty_step_ = step;
        commission_type_ = type;
        commission_value_ = fee;
    }
    void on_source_bar(const Bar&) override {}
    const auto& lots() const { return pyramid_entries_; }
    using BacktestEngine::open_entry_commission;
    using BacktestEngine::position_entry_name;
    using PineStrategyHost::closed_trade_exit_id;
    using PineStrategyHost::closed_trade_exit_id_equals;
    report::ReportReplay* replay() const { return report_replay_state(); }
    void paid(std::size_t i, double amount) { pyramid_entries_.at(i).entry_commission_account = amount; }
    std::uint64_t fills() const { return broker_fill_event_seq_; }
    using source::PineStrategyHost::open_trade_max_runup_percent;
    using source::PineStrategyHost::open_trade_max_drawdown_percent;
    using source::PineStrategyHost::closed_trade_max_runup_percent;
    using source::PineStrategyHost::closed_trade_max_drawdown_percent;

    void check_open_ratios() {
        current_bar_.close = -10;
        auto& lot = pyramid_entries_.at(0);
        lot.max_runup = 4;
        lot.max_drawdown = 2;
        lot.sampled_max_runup = 6;
        lot.sampled_max_drawdown = 1;
        // Recorded on TradingView (2026-12-15): a gain on negative cost gives a negative return.
        assert(open_trade_profit_percent(0) == -25.0);
        assert(BacktestEngine::open_trade_max_runup_percent(0) == 0.0);
        assert(BacktestEngine::open_trade_max_drawdown_percent(0) == 0.0);
        // Recorded on TradingView (2026-12-15): on negative cost the loss gives the run-up and the gain gives the drawdown.
        assert(open_trade_max_runup_percent(0) == 6.25);
        assert(open_trade_max_drawdown_percent(0) == 37.5);
    }

    void check_closed_ratios() const {
        // Recorded on TradingView (2026-12-15): the trade list uses signed entry cost.
        assert(closed_trade(0).pnl_pct == -25.0);
        assert(BacktestEngine::closed_trade_max_runup_percent(0) == 0.0);
        assert(BacktestEngine::closed_trade_max_drawdown_percent(0) == 0.0);
        // Recorded on TradingView (2026-12-15): the cash extremes swap sides at negative cost after closing too.
        assert(closed_trade_max_runup_percent(0) == 12.5);
        assert(closed_trade_max_drawdown_percent(0) == 25.0);
    }

    void observe_actions() { stream_observe_actions_ = true; }
    mutable std::string opening_id;
    void source_stream_entry_comment(const PyramidEntry& lot, std::string& text) const override {
        source::PineStrategyHost::source_stream_entry_comment(lot, text);
        opening_id = lot.entry_id;
    }
};

struct Book {
    Host host;
    source::OrderLink link;
    RunRef run;

    void settle(const Fill& fill) { run.settle(fill, fill.label); }

    Book(CommissionType type, double fee, bool close_by_id, double step = 1)
        : host(type, fee, step), link(host), run(source::OrderLinkTest::run(link)) {
        run.settings.close_by_id = close_by_id;
        run.market.step = step;
        run.bar.time_ms = 7000;
        run.bar.index = 7;
    }

    Call call(Note::Kind kind, const std::string& id, const std::string& comment) {
        Call result;
        result.ref = run.note(kind, id, comment);
        result.text = run.text(comment);
        return result;
    }

    void position(double units, double average, std::size_t lots, std::size_t rows,
                  std::uint64_t fills) const {
        assert(host.BacktestEngine::live_position_size() == units);
        // The physical book keeps a numeric value even when it is flat.
        assert(host.BacktestEngine::position_avg_price() == average);
        assert(host.lots().size() == lots);
        if (run.settings.close_by_id) assert(run.held.size() == lots);
        assert(host.closed_trade_count() == rows);
        assert(run.closed == rows);
        assert(host.fills() == fills);
        assert(run.last_opening == fills);
    }

    void lot(std::size_t index, order_machine::Ticket ticket, std::uint64_t opening,
             const char* id, const char* comment, double price, double units, double fee) const {
        const auto& entry = host.lots().at(index);
        if (run.settings.close_by_id) assert(run.held.at(ticket).opening == opening);
        assert(entry.entry_incarnation == opening);
        assert(entry.entry_id == id && entry.entry_comment == comment);
        assert(entry.price == price && entry.qty == units);
        assert(host.open_entry_commission(entry) == fee);
    }

    void row(std::size_t index, const char* entry, const char* entry_comment, double from,
             const char* exit, const char* exit_comment, double to, double units, double fee,
             CloseCause cause = CloseCause::Unspecified, bool bracket = false) const {
        const Trade trade = host.closed_trade(index);
        assert(trade.entry_id == entry && trade.entry_comment == entry_comment);
        assert(trade.exit_id == exit && trade.exit_comment == exit_comment);
        assert(trade.entry_price == from && trade.exit_price == to);
        assert((trade.is_long ? trade.qty : -trade.qty) == units);
        assert(trade.commission == fee);
        assert(trade.close_cause == cause && trade.exit_from_bracket == bracket);
    }
};

// Recorded on TradingView (2026-12-15): weight even one entry and divide by position size, derived numbers
void weighted_entry_after_cut() {
    Book b(CommissionType::CASH_PER_CONTRACT, 0, false, 0.0001);
    constexpr double average = 0.10000000000000002;
    b.settle({b.call(Note::Entry, "first", ""), Side::Buy, 30000, .10, {}, 30000, 17});
    b.position(3, average, 1, 0, 1);
    // Recorded on TradingView (2026-12-15): a size returns as the same step count, derived numbers
    b.settle({b.call(Note::Entry, "second", ""), Side::Buy, 43000, .10, {}, 43000, 23});
    b.position(7.3, (3 * .10 + 4.3 * .10) / 7.3, 2, 0, 2);
    assert(order_action::whole_steps(b.host.BacktestEngine::live_position_size(), 0.0001) == 73000);
    b.settle({b.call(Note::Order, "cut", ""), Side::Sell, 43000, .20, {{17, 30000}, {23, 13000}}});
    b.position(3, average, 1, 2, 3);
}

void exit_names_younger_lot(bool close_by_id) {
    Book b(CommissionType::CASH_PER_CONTRACT, 1, close_by_id);
    b.settle({b.call(Note::Entry, "older", "first"), Side::Buy, 2, 10, {}, 2, 17});
    b.settle({b.call(Note::Entry, "younger", "next"), Side::Buy, 2, 14, {}, 2, 23});
    b.position(4, 12, 2, 0, 2);
    assert(b.host.position_entry_name() == "younger");
    Fill exit{b.call(Note::Exit, "out", "take"), Side::Sell, 2, 18, {{23, 2}}};
    exit.owner = 23;
    b.settle(exit);
    if (close_by_id) {
        b.position(2, 10, 1, 1, 3);
        b.row(0, "younger", "next", 14, "out", "take", 18, 2, 4, CloseCause::Unspecified, true);
        b.lot(0, 17, 1, "older", "first", 10, 2, 2);
    } else {
        b.position(2, 14, 1, 1, 3);
        b.row(0, "older", "first", 10, "out", "take", 18, 2, 4, CloseCause::Unspecified, true);
        b.lot(0, 23, 2, "younger", "next", 14, 2, 2);
    }
}

void one_taken_lot_closes_two_trades() {
    Book b(CommissionType::CASH_PER_ORDER, 6, false);
    b.settle({b.call(Note::Entry, "older", ""), Side::Buy, 1, 8, {}, 1, 13});
    b.settle({b.call(Note::Entry, "younger", ""), Side::Buy, 3, 12, {}, 3, 29});
    b.position(4, 11, 2, 0, 2);
    Fill exit{b.call(Note::Exit, "out", "take"), Side::Sell, 3, 16, {{29, 3}}};
    exit.owner = 29;
    b.settle(exit);
    b.position(1, 12, 1, 2, 3);
    b.row(0, "older", "", 8, "out", "take", 16, 1, 8, CloseCause::Unspecified, true);
    b.row(1, "younger", "", 12, "out", "take", 16, 2, 8, CloseCause::Unspecified, true);
    b.lot(0, 29, 2, "younger", "", 12, 1, 2);
}

void weighted_price_after_partial_close() {
    Book b(CommissionType::PERCENT, 0, false, 0.1);
    b.settle({b.call(Note::Entry, "first", ""), Side::Buy, 2, 3, {}, 2, 17});
    b.settle({b.call(Note::Close, "first", ""), Side::Sell, 1, 4, {{17, 1}}});
    const auto& lot = b.host.lots().at(0);
    const double weighted = lot.price * lot.qty / lot.qty;
    assert(weighted != lot.price);
    b.position(0.1, weighted, 1, 1, 2);
}

void excursion_percent_at_a_constant_rate() {
    Book b(CommissionType::PERCENT, 0, false);
    b.run.rate = 0.1;
    auto& account = b.run.account;
    account.rate(b.run.rate);
    const auto entry = b.call(Note::Entry, "lot", "");
    account.booked({17, 3, 4, true, entry.ref, 3, {}}, 0);
    b.run.deliver({{}, Side::Buy, 3, 4, {}, 3, 17}, entry);
    account.look(7, 0);
    account.look(1, 0);
    b.run.update_open_excursions();

    // The open lot carries money per unit in current units. The closed
    // lot carries the amount in account currency.
    constexpr double per_unit = 3.0 * 0.1;
    constexpr double open_pct = per_unit * (3.0 / 0.1) / 12.0 * 100.0;
    constexpr double closed_pct = 0.9 / 12.0 * 100.0;
    assert(b.host.open_trade_max_runup_percent(0) == open_pct);
    assert(b.host.open_trade_max_drawdown_percent(0) == open_pct);
    const auto close = b.call(Note::Close, "lot", "");
    account.booked({17, 3, 4, false, close.ref, 3, {{17, 3}}}, 0);
    b.run.deliver({{}, Side::Sell, 3, 4, {{17, 3}}}, close);
    assert(b.host.closed_trade_max_runup_percent(0) == closed_pct);
    assert(b.host.closed_trade_max_drawdown_percent(0) == closed_pct);
}

void negative_entry_cost_percentages() {
    Book b(CommissionType::PERCENT, 0, false);
    b.settle({b.call(Note::Entry, "short", ""), Side::Sell, 2, -8, {}, 2, 17});
    b.host.check_open_ratios();
    b.settle({b.call(Note::Close, "short", ""), Side::Buy, 2, -10, {{17, 2}}});
    b.host.check_closed_ratios();
}

void fifo_slices_keep_ticket_and_profit_precision() {
    constexpr double fee = 1.0 + 0x1p-34;
    constexpr double rate = 1.0 + 0x1p-36;
    Book b(CommissionType::CASH_PER_ORDER, fee, false);
    b.run.rate = rate;
    b.settle({b.call(Note::Entry, "older", ""), Side::Buy, 4, -8, {}, 4, 17});
    b.settle({b.call(Note::Entry, "younger", ""), Side::Buy, 2, -8, {}, 2, 23});

    // The younger child's ticket closes half the older lot. The next
    // ticket closes the other half and the entire younger lot.
    const auto exit = b.call(Note::Exit, "all", "");
    b.run.children = {Fill{exit, Side::Sell, 2, -7, {{23, 2}}},
                      Fill{exit, Side::Sell, 4, -7, {{17, 4}}}};
    b.run.children[0].owner = 23;
    b.run.children[1].owner = 17;
    for (const auto ticket : {17, 17, 23}) {
        order_machine::Account::Closed cut{};
        cut.lot = ticket;
        cut.steps = 2;
        b.run.rows.push_back(cut);
    }
    b.run.child_rows = b.run.rows.size();
    const bool booked = b.run.book_children();
    assert(booked);
    b.position(0, 0, 0, 3, 4);
    const auto first = b.host.closed_trade(0);
    const auto second = b.host.closed_trade(1);
    const auto last = b.host.closed_trade(2);
    // Recorded on TradingView (2026-12-15): cut each share but keep the profit, derived numbers
    assert(first.commission == 1.5);
    assert(second.commission == 1);
    assert(last.commission == 1.5);
    assert(first.pnl == 2 * rate - 0.5 - 1);
    assert(second.pnl == 2 * rate - 0.5 - 0.5);
    assert(last.pnl == 2 * rate - 1 - 0.5);
    // Recorded on TradingView (2026-12-15): a closed slice uses its own signed entry cost.
    // "A commission in percent counts from the booked price, one per contract from the units,
    // one per order is shared out among what the order closes and opens, by units."
    assert(first.pnl_pct == (2 * rate - 0.5 - 1) / (-8 * 2 * rate) * 100);
}

void fifo_children_keep_the_paid_entry_amount() {
    Book b(CommissionType::CASH_PER_ORDER, 6, false);
    b.settle({b.call(Note::Entry, "older", ""), Side::Buy, 1, 8, {}, 1, 13});
    b.host.paid(0, -2); // The earlier execution received a rebate.
    b.settle({b.call(Note::Entry, "younger", ""), Side::Buy, 2, 12, {}, 2, 29});

    const auto exit = b.call(Note::Exit, "out", "take");
    Fill younger{exit, Side::Sell, 2, 16, {{29, 2}}};
    Fill older{exit, Side::Sell, 1, 16, {{13, 1}}};
    younger.owner = 29;
    older.owner = 13;
    b.run.children = {younger, older};
    b.run.rows = {{13, 1, 8, 16, -2, 3, 7, 0, 0, 0, 0},
                  {29, 1, 12, 16, 3, 3, -2, 0, 0, 0, 0},
                  {29, 1, 12, 16, 3, 6, -5, 0, 0, 0, 0}};
    b.run.child_rows = b.run.rows.size();
    const bool booked = b.run.book_children();
    assert(booked);
    // FIFO gives the older lot half the first exit fee.
    // Its opening rebate reduces the total charge.
    b.row(0, "older", "", 8, "out", "take", 16, 1, 1, CloseCause::Unspecified, true);

    // The one-point gain is lost when the entry credit is applied.
    // The exit then takes that credit back.
    Book large(CommissionType::CASH_PER_ORDER, 0x1p55, false);
    large.settle({large.call(Note::Entry, "older", ""), Side::Buy, 1, 15, {}, 1, 13});
    large.host.paid(0, -0x1p54);
    large.settle({large.call(Note::Entry, "younger", ""), Side::Buy, 2, 16, {}, 2, 29});
    younger.label = older.label = large.call(Note::Exit, "out", "take");
    large.run.children = {younger, older};
    large.run.rows = {{13, 1, 15, 16, -0x1p54, 0x1p54, 0, 0, 0, 0, 0},
                      {29, 1, 16, 16, 0x1p54, 0x1p54, -0x1p55, 0, 0, 0, 0},
                      {29, 1, 16, 16, 0x1p54, 0x1p55, -0x1.8p55, 0, 0, 0, 0}};
    large.run.child_rows = large.run.rows.size();
    const bool split = large.run.book_children();
    assert(split && large.host.closed_trade_count() == 3);
    assert(large.host.closed_trade(0).commission == 0);
    assert(large.host.closed_trade(0).pnl == 0);
}

struct TicketParts {
    double ticket, paid, one_in, two_in, one_out, two_out;
};

// Recorded on TradingView (2026-12-15): each part uses the ticket as written.
constexpr TicketParts thirds{1.0000000004, 1, 0.3333333335, 0.6666666669, 0.3333333335, 0.6666666669};

void book_fifo_children(Book& b, const TicketParts& parts, double price) {
    b.settle({b.call(Note::Entry, "older", ""), Side::Buy, 1, 10, {}, 1, 13});
    b.settle({b.call(Note::Entry, "younger", ""), Side::Buy, 3, 10, {}, 3, 29});
    const auto exit = b.call(Note::Exit, "out", "take");
    Fill younger{exit, Side::Sell, 3, price, {{29, 3}}};
    Fill older{exit, Side::Sell, 1, price, {{13, 1}}};
    younger.owner = 29;
    older.owner = 13;
    b.run.children = {younger, older};
    const double gross = price - 10;
    b.run.rows = {{13, 1, 10, price, parts.paid, parts.one_out, gross - parts.paid - parts.one_out, 0, 0, 0, 0},
                  {29, 2, 10, price, parts.two_in, parts.two_out, 2 * gross - parts.two_in - parts.two_out, 0, 0, 0, 0},
                  {29, 1, 10, price, parts.one_in, parts.paid, gross - parts.one_in - parts.paid, 0, 0, 0, 0}};
    b.run.child_rows = b.run.rows.size();
    const bool booked = b.run.book_children();
    assert(booked && b.host.closed_trade_count() == 3);
}

void fifo_children_keep_full_precision() {
    constexpr double price = 11.33333333;
    Book b(CommissionType::CASH_PER_ORDER, thirds.ticket, false);
    book_fifo_children(b, thirds, price);
    const double gross = price - 10;
    assert(b.host.closed_trade(0).commission == 1 + 0.3333333335);
    assert(b.host.closed_trade(0).pnl == gross - 1 - 0.3333333335);
    assert(b.host.closed_trade(1).entry_commission == 0.6666666669);
    assert(b.host.closed_trade(2).entry_commission == 0.3333333335);
    assert(b.host.closed_trade(1).commission == 0.6666666669 + 0.6666666669);
    assert(b.host.closed_trade(2).commission == 0.3333333335 + 1);
}

void fifo_replay_preserves_the_ticket() {
    // Derived from the general path (no special case); no TradingView reading; internal: no visible output
    // A negative zero distinguishes the booked zero from an empty slot.
    constexpr TicketParts zero{-0.0, -0.0, -0.0, -0.0, -0.0, -0.0};
    for (const auto& parts : {thirds, zero}) {
        const double ticket = parts.ticket;
        Book b(CommissionType::CASH_PER_ORDER, ticket, false);
        const int configured = b.host.set_report_replay_v1("recut", "recut");
        assert(configured == 0 && b.host.replay());
        book_fifo_children(b, parts, 12);
        for (std::size_t i = 0; i < 3; ++i) {
            const auto row = b.host.replay()->trade(i);
            assert(row.fifo && row.whole_exit_fee == ticket && row.transaction_fee == ticket);
            assert(std::signbit(row.whole_exit_fee) == std::signbit(ticket));
            assert(std::signbit(row.transaction_fee) == std::signbit(ticket));
        }
    }
}

void selected_lots_and_turn() {
    Book b(CommissionType::CASH_PER_CONTRACT, 2, true);
    b.settle({b.call(Note::Entry, "first", "start"), Side::Buy, 4, 10, {}, 4, 31});
    b.position(4, 10, 1, 0, 1);
    b.lot(0, 31, 1, "first", "start", 10, 4, 8);

    b.settle({b.call(Note::Order, "second", "add"), Side::Buy, 2, 16, {}, 2, 45});
    b.position(6, 12, 2, 0, 2);
    b.lot(1, 45, 2, "second", "add", 16, 2, 4);

    Fill refused{};
    refused.refused = true;
    b.settle(refused);
    b.position(6, 12, 2, 0, 2);

    b.run.bar.time_ms = 9000;
    b.run.bar.index = 9;
    b.settle({b.call(Note::Close, "second", "take"), Side::Sell, 2, 17, {{45, 2}}});
    b.position(4, 10, 1, 1, 3);
    b.row(0, "second", "add", 16, "__close__second", "take", 17, 2, 8);
    const auto second = b.host.closed_trade(0);
    assert(second.entry_incarnation == 2);
    assert(second.entry_time == 7000 && second.exit_time == 9000);
    assert(second.entry_bar_index == 7 && second.exit_bar_index == 9);

    b.settle({b.call(Note::Order, "less", "trim"), Side::Sell, 1, 14, {{31, 1}}});
    b.position(3, 10, 1, 2, 4);
    b.row(1, "first", "start", 10, "less", "trim", 14, 1, 4);
    b.lot(0, 31, 1, "first", "start", 10, 3, 6);
    assert(b.run.held.at(31).steps == 3);

    b.settle({b.call(Note::Entry, "short", "turn"), Side::Sell, 5, 9, {{31, 3}}, 2, 71});
    b.position(-2, 9, 1, 3, 5);
    b.row(2, "first", "start", 10, "short", "turn", 9, 3, 12);
    b.lot(0, 71, 5, "short", "turn", 9, 2, 4);

    Fill margin{{}, Side::Buy, 2, 8, {{71, 2}}};
    margin.margin = true;
    margin.terms.lot_id = b.run.margin_call_id(0);
    b.settle(margin);
    b.position(0, 0, 0, 4, 6);
    b.row(3, "short", "turn", 9, "__margin_call__", "Margin call", 8, -2, 8,
          CloseCause::Liquidation);
}

void margin_order_names_across_a_turn() {
    Book b(CommissionType::PERCENT, 0, true);
    b.settle({b.call(Note::Entry, "held", ""), Side::Sell, 1, 128, {}, 1, 17});
    b.host.observe_actions();
    // The remainder and the close carry the same public name.
    Fill call{{}, Side::Buy, 5, 131, {{17, 1}}, 4, 23};
    call.margin = true;
    call.terms.lot_id = b.run.margin_call_id(0);
    b.settle(call);
    assert(b.host.opening_id == "__margin_call__");
    assert(b.host.position_entry_name() == "__margin_call__");
    assert(b.host.stream_order_actions_len() == 2);
    assert(b.host.stream_order_action_at(0).order_id == "__margin_call__");
    assert(b.host.stream_order_action_at(1).order_id == "__margin_call__");
    assert(b.host.closed_trade(0).exit_id == "__margin_call__");
    assert(b.host.closed_trade_exit_id(0) == "__margin_call__");
    assert(b.host.closed_trade(0).exit_comment == "Margin call");
    assert(b.host.stream_order_action_at(0).comment == "Margin call");
    b.settle({b.call(Note::CloseAll, "", ""), Side::Sell, 4, 131, {{23, 4}}});
    assert(b.host.closed_trade(1).entry_id == "__margin_call__");
}

void margin_rows_keep_entry_comments() {
    Book b(CommissionType::PERCENT, 0, false);
    b.settle({b.call(Note::Entry, "A", "first"), Side::Buy, 2, 10, {}, 2, 17});
    b.settle({b.call(Note::Entry, "B", "second"), Side::Buy, 4, 12, {}, 4, 23});
    Fill call{{}, Side::Sell, 3, 8, {{17, 2}, {23, 1}}};
    call.margin = true;
    call.terms.lot_id = b.run.margin_call_id(7);
    b.settle(call);
    b.position(3, 12, 1, 2, 3);
    b.row(0, "A", "first", 10, "__margin_call__", "Margin call", 8, 2, 0, CloseCause::Liquidation);
    b.row(1, "B", "second", 12, "__margin_call__", "Margin call", 8, 1, 0, CloseCause::Liquidation);
}

void close_order_names_without_a_script() {
    const auto check = [](pine::orders::Call order, const char* expected) {
        Book b(CommissionType::PERCENT, 0, false);
        const double none = std::numeric_limits<double>::quiet_NaN();
        b.link.bar({10, 10, 10, 10, 60000, 0, 0}, [&](const auto&, bool) {
            b.link.entry("B", true, none, none, 1, "", "", 0);
        });
        b.link.bar({10, 10, 10, 10, 120000, 1, 0}, [&](const auto&, bool) {
            order.function = pine::orders::Function::Close;
            order.ref = b.run.note(Note::Close, "B", "");
            b.run.machine.close(order, {"B"}, QuantityIntent::all());
        });
        b.host.observe_actions();
        b.link.bar({10, 10, 10, 10, 180000, 2, 0}, [](const auto&, bool) {});
        if (b.host.stream_order_actions_len() != 1 || b.host.trade_count() != 1) {
            std::cerr << "NOT COMPARED close '" << expected << "': actions "
                      << b.host.stream_order_actions_len() << "/1, trades "
                      << b.host.trade_count() << "/1\n";
            throw std::runtime_error("missing close");
        }
        const auto& action = b.host.stream_order_action_at(0);
        const auto& row = b.host.materialize_report_trade(0);
        if (action.is_entry || action.order_id != expected
            || row.exit_id != "Close entry(s) order B" || row.exit_comment != row.exit_id) {
            std::cerr << "FAIL close order '" << action.order_id << "'/'" << expected
                      << "', trade id '" << row.exit_id << "', comment '" << row.exit_comment
                      << "', expected 'Close entry(s) order B' for both\n";
            throw std::runtime_error("wrong close name");
        }
    };
    check({"nc1", "nc1"}, "nc1");
    check({}, "");
}

void one_exit_over_three_lots() {
    Book b(CommissionType::PERCENT, 12.5, false);
    b.run.rate = 2;
    b.settle({b.call(Note::Entry, "a", "low"), Side::Buy, 1, 8, {}, 1, 19});
    b.settle({b.call(Note::Entry, "b", "middle"), Side::Buy, 2, 12, {}, 2, 14});
    b.settle({b.call(Note::Entry, "c", "high"), Side::Buy, 1, 16, {}, 1, 23});
    b.position(4, 12, 3, 0, 3);
    b.lot(0, 19, 1, "a", "low", 8, 1, 2);
    b.lot(1, 14, 2, "b", "middle", 12, 2, 6);
    b.lot(2, 23, 3, "c", "high", 16, 1, 4);

    b.run.rate = 1;
    auto exit = b.call(Note::Exit, "out", "common");
    exit.text = b.run.text("upper leg");
    b.settle({exit, Side::Sell, 4, 20, {{19, 1}, {14, 2}, {23, 1}}});
    b.position(0, 0, 0, 3, 4);
    b.row(0, "a", "low", 8, "out", "upper leg", 20, 1, 4.5, CloseCause::Unspecified, true);
    b.row(1, "b", "middle", 12, "out", "upper leg", 20, 2, 11, CloseCause::Unspecified, true);
    b.row(2, "c", "high", 16, "out", "upper leg", 20, 1, 6.5, CloseCause::Unspecified, true);
}

void one_fee_across_a_turn(bool close_by_id) {
    Book b(CommissionType::CASH_PER_ORDER, 16, close_by_id);
    b.settle({b.call(Note::Entry, "one", "start"), Side::Sell, 1, 24, {}, 1, 5});
    b.settle({b.call(Note::Entry, "two", "add"), Side::Sell, 3, 20, {}, 3, 7});
    b.position(-4, 21, 2, 0, 2);
    b.lot(0, 5, 1, "one", "start", 24, 1, 16);
    b.lot(1, 7, 2, "two", "add", 20, 3, 16);

    b.settle({b.call(Note::Exit, "leave", "common"), Side::Buy, 8, 22,
                  {{5, 1}, {7, 3}}, 4, 9});
    b.position(4, 22, 1, 2, 3);
    b.row(0, "one", "start", 24, "leave", "common", 22, -1, 18, CloseCause::Unspecified, true);
    b.row(1, "two", "add", 20, "leave", "common", 22, -3, 22, CloseCause::Unspecified, true);
    b.lot(0, 9, 3, "leave", "common", 22, 4, 8);
    const double first = b.host.closed_trade(0).commission - 16;
    const double second = b.host.closed_trade(1).commission - 16;
    assert(first + second + b.host.lots().front().entry_fee(4) == 16);
}

void last_step(bool close_by_id) {
    constexpr double step = 0.001;
    Book b(CommissionType::PERCENT, 0, close_by_id, step);
    b.settle({b.call(Note::Entry, "small", ""), Side::Buy, 10, 8, {}, 10, 37});
    b.position(0.010, 8, 1, 0, 1);
    const auto cut = b.call(Note::Close, "small", "part");
    b.settle({cut, Side::Sell, 1, 9, {{37, 1}}});
    b.position(900000 * 0.00000001, 8, 1, 1, 2);
    b.row(0, "small", "", 8, "__close__small", "part", 9, 0.001, 0);
    b.settle({cut, Side::Sell, 8, 10, {{37, 8}}});
    // expectation corrected: 0.010 - 0.001 - 0.008 -> step, because nine minus eight leaves one.
    assert(b.host.lots().at(0).qty == step);
    assert(b.run.held.at(37).steps == 1);
    b.position(step, 8, 1, 2, 3);
    b.row(1, "small", "", 8, "__close__small", "part", 10, 0.008, 0);
    b.settle({b.call(Note::CloseAll, "", ""), Side::Sell, 1, 11, {{37, 1}}});
    b.position(0, 0, 0, 3, 4);
    assert(b.run.held.empty());
    b.row(2, "small", "", 8, "__close__", "", 11, step, 0);
    // Recorded on TradingView (2026-12-15): A close of every lot shows the position name.
    assert(b.host.closed_trade_exit_id_equals(2, "Close position order"));
    assert(!b.host.closed_trade_exit_id_equals(2, b.host.closed_trade(2).exit_id));
}

void bracket_and_close_names() {
    Book b(CommissionType::PERCENT, 0, false);
    b.settle({b.call(Note::Entry, "A", ""), Side::Buy, 3, 10, {}, 3, 17});
    const std::string id = "__close__A";
    const std::string wide = id + std::string(256, 'x');
    b.settle({b.call(Note::Exit, id, ""), Side::Sell, 1, 12, {{17, 1}}});
    b.settle({b.call(Note::Exit, wide, ""), Side::Sell, 1, 14, {{17, 1}}});
    b.settle({b.call(Note::Close, "A", ""), Side::Sell, 1, 16, {{17, 1}}});
    // Recorded on TradingView (2026-12-15): An exit keeps its own id even when it names a close.
    assert(b.host.closed_trade_exit_id(0) == id);
    assert(b.host.closed_trade_exit_id(2) == "Close entry(s) order A");
    assert(b.host.closed_trade_exit_id(1) == wide);
    assert(b.host.closed_trade_exit_id_equals(0, id));
    assert(b.host.closed_trade_exit_id_equals(1, wide));
    assert(!b.host.closed_trade_exit_id_equals(0, b.host.closed_trade_exit_id(2)));
}

void close_surplus_and_limits() {
    using Reason = pine::orders::Risk::Reason;
    Book b(CommissionType::PERCENT, 0, false);
    assert(!b.run.close_for(pine::orders::Risk::Reason::None));
    b.settle({b.call(Note::Entry, "seed", ""), Side::Buy, 1, 6, {}, 1, 6});
    Fill turn{b.call(Note::Close, "seed", "return"), Side::Sell, 3, 7, {{6, 1}}, 2, 8};
    // An explicit order name can also be the ledger's spelling.
    turn.terms.lot_id = "__close__seed";
    b.settle(turn);
    b.position(-2, 7, 1, 1, 2);
    b.row(0, "seed", "", 6, "__close__seed", "return", 7, 1, 0);
    b.lot(0, 8, 2, "__close__seed", "return", 7, 2, 0);

    const char* loss = "Close Position (Max intraday Loss)";
    const auto loss_close = b.run.close_for(Reason::LossPerDay).value();
    b.run.notes.at(loss_close.ref).id = "loss";
    b.settle({loss_close.sender(), Side::Buy, 2, 8, {{8, 2}}});
    b.position(0, 0, 0, 2, 3);
    b.row(1, "__close__seed", "return", 7, "", loss, 8, -2, 0, CloseCause::RiskLimit);

    // Without an issuer id, the opening remainder has no name.
    Book unnamed(CommissionType::PERCENT, 0, false);
    unnamed.settle({unnamed.call(Note::Entry, "seed", ""), Side::Buy, 1, 6, {}, 1, 6});
    unnamed.host.observe_actions();
    unnamed.settle({unnamed.call(Note::Close, "seed", "return"), Side::Sell, 3, 7, {{6, 1}}, 2, 8});
    unnamed.row(0, "seed", "", 6, "__close__seed", "return", 7, 1, 0);
    unnamed.lot(0, 8, 2, "", "return", 7, 2, 0);
    assert(unnamed.host.stream_order_actions_len() == 2);
    assert(unnamed.host.stream_order_action_at(0).order_id.empty());
    assert(unnamed.host.stream_order_action_at(1).order_id.empty());
    unnamed.settle({unnamed.call(Note::CloseAll, "", ""), Side::Buy, 2, 8, {{8, 2}}});
    assert(unnamed.host.closed_trade(1).entry_id.empty());

    const char* cap = "Close Position (Max number of filled orders in one day)";
    b.settle({b.call(Note::Order, "next", ""), Side::Buy, 1, 9, {}, 1, 12});
    const auto cap_close = b.run.close_for(Reason::FillsPerDay).value();
    b.run.notes.at(cap_close.ref).id = "cap";
    b.settle({cap_close.sender(), Side::Sell, 1, 10, {{12, 1}}});
    b.position(0, 0, 0, 3, 5);
    b.row(2, "next", "", 9, "", cap, 10, 1, 0, CloseCause::FillCap);

    const char* streak = "Close Position (Max consecutive loss days)";
    b.settle({b.call(Note::Entry, "last", ""), Side::Buy, 1, 10, {}, 1, 15});
    b.settle({b.run.close_for(Reason::LosingDays).value().sender(), Side::Sell, 1, 9, {{15, 1}}});
    b.row(3, "last", "", 10, "", streak, 9, 1, 0, CloseCause::Unspecified);
}

void drawdown_cause_follows_the_order() {
    Book b(CommissionType::PERCENT, 0, false);
    const auto entry = b.call(Note::Entry, "held", "");
    const auto close = b.run.close_for(pine::orders::Risk::Reason::Drawdown).value();
    b.settle({entry, Side::Buy, 1, 10, {}, 1, 17});
    b.settle({close.sender(), Side::Sell, 1, 8, {{17, 1}}});
    b.row(0, "held", "", 10, "", "Close Position (Max Drawdown)", 8, 1, 0, CloseCause::RiskLimit);

    // Change only the displayed text of the same risk close.
    b.run.notes.at(close.ref).comment = "Account limit";
    b.settle({entry, Side::Buy, 1, 10, {}, 1, 23});
    b.settle({close.sender(), Side::Sell, 1, 8, {{23, 1}}});
    b.row(1, "held", "", 10, "", "Account limit", 8, 1, 0, CloseCause::RiskLimit);
}

// TradingView multiplies and divides even for one surviving lot. A reversal
// starts at the new fill, and there is no average when the account is flat.
void weighted_survivor_and_reversal() {
    Book b(CommissionType::PERCENT, 0, true, 0.1);
    b.settle({b.call(Note::Entry, "A", ""), Side::Buy, 40, 2947, {}, 40, 1});
    b.settle({b.call(Note::Close, "A", ""), Side::Sell, 3, 2948, {{1, 3}}});
    const double residual = (b.host.position_avg_price() - 2947) * 1e12;
    assert(std::abs(residual + 0.454747350886464) < 1e-12);
    const double price = 295395 * 0.01;
    b.settle({b.call(Note::Entry, "B", ""), Side::Sell, 47, price, {{1, 37}}, 10, 2});
    assert(b.host.position_avg_price() == price);
    b.settle({b.call(Note::Close, "B", ""), Side::Buy, 10, price, {{2, 10}}});
    assert(is_na(b.host.position_avg_price()));
}

void split_exit(Book& b, double entry, double exit,
                order_machine::Steps small, order_machine::Steps large) {
    b.settle({b.call(Note::Entry, "B", ""), Side::Buy, small, entry, {}, small, 1});
    b.settle({b.call(Note::Entry, "A", ""), Side::Buy, large, entry, {}, large, 2});
    const auto call = b.call(Note::Exit, "X", "");
    Fill first{call, Side::Sell, large, exit, {{2, large}}};
    Fill second{call, Side::Sell, small, exit, {{1, small}}};
    first.owner = 2;
    second.owner = 1;
    b.run.children = {first, second};
    for (auto part : {std::pair{1, small}, std::pair{2, large - small}, std::pair{2, small}}) {
        order_machine::Account::Closed cut{};
        cut.lot = part.first;
        cut.steps = part.second;
        cut.entry = entry;
        cut.exit = exit;
        b.run.rows.push_back(cut);
    }
    b.run.child_rows = b.run.rows.size();
    const auto booked = b.run.book_children();
    if (!booked || b.host.trade_count() != 3) {
        std::cerr << "NOT COMPARED: expected three allocated slices, got " << b.host.trade_count() << '\n';
        throw std::runtime_error("incomplete close");
    }
}

void split_exit_spends_the_remaining_entry_fee() {
    // Recorded on TradingView: deduct "the entry fees that
    // lots still open have already paid". Matching the two routes bit
    // for bit is our own arithmetic.
    // The three units paid 1. One carries 0.3333333333, two carry
    // 0.6666666667, whatever the order of the cuts.
    constexpr double fee = 1.0 / 3;
    Book grouped(CommissionType::CASH_PER_CONTRACT, fee, false);
    split_exit(grouped, 1, 2, 2, 3);

    Book ordinary(CommissionType::CASH_PER_CONTRACT, fee, false);
    ordinary.settle({ordinary.call(Note::Entry, "B", ""), Side::Buy, 2, 1, {}, 2, 1});
    ordinary.settle({ordinary.call(Note::Entry, "A", ""), Side::Buy, 3, 1, {}, 3, 2});
    ordinary.settle({ordinary.call(Note::Close, "B", ""), Side::Sell, 2, 2, {{1, 2}}});
    ordinary.settle({ordinary.call(Note::Close, "A", ""), Side::Sell, 1, 2, {{2, 1}}});
    ordinary.settle({ordinary.call(Note::Close, "A", ""), Side::Sell, 2, 2, {{2, 2}}});
    if (ordinary.host.trade_count() != 3) {
        std::cerr << "NOT COMPARED: expected three ordinary closes, got "
                  << ordinary.host.trade_count() << '\n';
        throw std::runtime_error("incomplete close");
    }
    const auto same_bits = [](double a, double b) {
        return std::memcmp(&a, &b, sizeof a) == 0;
    };
    for (int i = 0; i < 3; ++i) {
        const auto slice = grouped.host.get_trade(i);
        const auto close = ordinary.host.get_trade(i);
        if (!same_bits(slice.entry_commission, close.entry_commission)
            || !same_bits(slice.cumulative_pnl, close.cumulative_pnl)) {
            std::cerr << "FAIL: slice " << i + 1 << " fee and balance " << std::hexfloat
                      << slice.entry_commission << ' ' << slice.cumulative_pnl
                      << " expected " << close.entry_commission << ' ' << close.cumulative_pnl << '\n';
            throw std::runtime_error("split and ordinary closes disagree");
        }
    }
}

void split_fees(double entry, double exit, std::size_t index, double expected) {
    Book b(CommissionType::PERCENT, 0.12345, false, 0.0001);
    split_exit(b, entry, exit, 12345, 31471);
    const auto row = b.host.get_trade(static_cast<int>(index));
    assert(row.entry_id == "A");
    assert(row.commission == expected);
}

// TradingView divides each slice's net result by its signed entry cost.
void split_returns() {
    Book b(CommissionType::PERCENT, 0, false);
    split_exit(b, -28.02, -19.93, 1000, 3000);
    for (int i = 0; i < 3; ++i) {
        const auto row = b.host.get_trade(i);
        assert(row.pnl == (i == 1 ? 16180 : 8090));
        assert(std::abs(row.pnl_pct + 28.8722341185) < 1e-9);
    }
}

void failed_part_ends_the_fill() {
    Book b(CommissionType::CASH_PER_ORDER, 1, true);
    b.settle({b.call(Note::Entry, "start", ""), Side::Buy, 2, 12, {}, 2, 33});
    const auto turn = b.call(Note::Order, "turn", "");
    try {
        b.settle({turn, Side::Sell, 3, std::numeric_limits<double>::quiet_NaN(),
                      {{33, 2}}, 1, 44});
        assert(false);
    } catch (const std::logic_error& error) {
        const std::string text = error.what();
        assert(text.find("close") != std::string::npos);
        assert(text.find("InvalidPrice") != std::string::npos);
    }
    assert(b.host.fills() == 1 && b.host.closed_trade_count() == 0);
    assert(b.run.closed == 0);
    b.lot(0, 33, 1, "start", "", 12, 2, 1);
}

} // namespace

int main() {
    weighted_survivor_and_reversal();
    split_exit_spends_the_remaining_entry_fee();
    // Recorded on TradingView (2026-12-15): add the two cut shares without another cut, derived numbers
    split_fees(2944.62, 2944.63, 1, 6.952556121 + 6.952579731);
    split_fees(2946.45, 2937.8, 2, 4.490361074 + 4.477178556);
    split_returns();
    weighted_entry_after_cut();
    exit_names_younger_lot(false);
    exit_names_younger_lot(true);
    one_taken_lot_closes_two_trades();
    weighted_price_after_partial_close();
    excursion_percent_at_a_constant_rate();
    negative_entry_cost_percentages();
    fifo_slices_keep_ticket_and_profit_precision();
    fifo_replay_preserves_the_ticket();
    fifo_children_keep_the_paid_entry_amount();
    fifo_children_keep_full_precision();
    selected_lots_and_turn();
    margin_order_names_across_a_turn();
    margin_rows_keep_entry_comments();
    close_order_names_without_a_script();
    one_exit_over_three_lots();
    one_fee_across_a_turn(false);
    one_fee_across_a_turn(true);
    last_step(false);
    last_step(true);
    bracket_and_close_names();
    close_surplus_and_limits();
    drawdown_cause_follows_the_order();
    failed_part_ends_the_fill();
}
