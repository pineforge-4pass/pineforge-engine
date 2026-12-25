#include "entry_amount_fixture.hpp"
#include "order_link_replay.hpp"

#include <cstdint>
#include <iostream>
#include <vector>

namespace {
using namespace entry_amount;

enum class Call { Whole, Units, Percent, Two, All, Reverse, Reopen, Add, Limit, Stop, Trail, NextOpen };

struct Row {
    const char* name;
    Call call;
    int closed, remaining, fills;
};

// Derived, not measured. Start with four units. Two separate entries
// close in two fills on the same print, before the daily limit latches.
// A new entry after a whole close opens two units from flat.
constexpr Row rows[] = {
    {"whole", Call::Whole, 4, 0, 2},
    {"quantity", Call::Units, 1, 3, 2},
    {"half", Call::Percent, 2, 2, 2},
    {"two closes", Call::Two, 6, 0, 4},
    {"close all", Call::All, 4, 0, 2},
    {"opposite entry", Call::Reverse, 4, -2, 3},
    {"same side entry", Call::Reopen, 4, 2, 3},
    {"held entry", Call::Add, 0, 5, 2},
    {"limit exit", Call::Limit, 4, 0, 2},
    {"stop exit", Call::Stop, 4, 0, 2},
    {"trailing exit", Call::Trail, 4, 0, 2},
    {"next open", Call::NextOpen, 4, 0, 2},
};

constexpr double entry_price = 100, close_price = 103, next_price = 109;
constexpr std::int64_t minute = 60'000;

class Book final : public Host {
public:
    Book(Call call, int side, int limit)
        : Host(Amount::Fixed, call != Call::NextOpen, 2),
          signal(call == Call::Two || call == Call::NextOpen ? 2 : 1),
          call_(call), buy_(side > 0) {
        if (limit) set_pine_risk_max_intraday_filled_orders(limit);
    }

    void on_source_bar(const Bar& bar) override {
        last_bar = pine_bar_index();
        if (last_bar == 0) strategy_entry("A", buy_, missing, missing, 4);
        if (last_bar == 1 && call_ == Call::Two)
            strategy_entry("B", buy_, missing, missing, 2);
        if (last_bar != signal) return;
        switch (call_) {
        case Call::Whole:
        case Call::NextOpen: strategy_close("A"); break;
        case Call::Units: strategy_close("A", "", 1); break;
        case Call::Percent: strategy_close("A", "", missing, 50); break;
        case Call::Two:
            strategy_close("A", "", missing, missing, false, 1);
            strategy_close("B", "", missing, missing, false, 2);
            break;
        case Call::All: strategy_close_all(); break;
        case Call::Reverse:
        case Call::Reopen:
            strategy_close("A");
            strategy_entry("new", call_ == Call::Reopen ? buy_ : !buy_, missing, missing, 2);
            break;
        case Call::Add: strategy_entry("new", buy_); break;
        case Call::Limit:
        case Call::Stop:
        case Call::Trail: {
            // The close is through the limit or stop, or right at a trail
            // with zero offset. Each named leg waits for the closing flush.
            const double step = buy_ ? 1 : -1;
            strategy_exit("exit", "A", call_ == Call::Limit ? bar.close - step : missing,
                          call_ == Call::Stop ? bar.close + step : missing, missing,
                          call_ == Call::Trail ? 0 : missing,
                          call_ == Call::Trail ? bar.close : missing, 100, "", 4);
            break;
        }
        }
    }

    void on_native_applied_event(const no::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext& context) override {
        Host::on_native_applied_event(event, context);
        if (event.interval_index() >= signal)
            points.push_back(event.cursor.point);
    }

    int charged() const {
        const auto& risk = source::OrderLinkTest::active(link_).risk;
        return risk.limits().fills_per_day > 0 ? static_cast<int>(risk.fills()) : 0;
    }
    std::int64_t new_entry_time() const { return open_trade_entry_time(call_ == Call::Add ? 1 : 0); }

    const int signal;
    std::vector<pineforge::NativeCoordinate> points;

private:
    Call call_;
    bool buy_;
};

bool check(const Row& row, int side, int limit, int prints, bool ticks) {
    Book book(row.call, side, limit);
    const auto fail = [&](const char* why) -> std::ostream& {
        return std::cerr << "FAIL " << row.name << (side > 0 ? " long" : " short")
                         << " limit " << limit << " prints " << prints
                         << (ticks ? " ticks: " : " bar: ") << why;
    };
    const auto accepted = [&](bool result, const char* step) {
        if (result && book.last_error().empty() && book.last_run_status() == 0) return true;
        fail("NOT COMPARED: ") << step << " accepted " << result << "/1, status "
                              << book.last_run_status() << "/0, error '" << book.last_error()
                              << "'/''\n";
        return false;
    };
    const Bar warmup[] = {flat(0, entry_price), flat(1, entry_price)};
    if (!accepted(book.stream_begin(warmup, book.signal, "1", "1"), "begin")) return false;
    const bool two = row.call == Call::Two;
    const bool next = row.call == Call::NextOpen;
    const int held = side * (two ? 6 : 4);
    const auto before_close = [&] {
        if (book.live_position_size() == held && book.trade_count() == 0
            && book.last_bar == book.signal - 1) return true;
        fail("NOT COMPARED: before close, position ") << book.live_position_size() << '/' << held
            << ", trades " << book.trade_count() << "/0, bar " << book.last_bar
            << '/' << book.signal - 1 << '\n';
        return false;
    };
    if (!before_close()) return false;
    const auto open = flat(book.signal, close_price).timestamp;
    const auto end = open + minute;
    const double prices[] = {101, 97, close_price};
    const auto last_print = open + 1 + (prints - 1) * 20'000;
    if (!ticks) {
        const Bar whole = prints == 1
            ? Bar{close_price, close_price, close_price, close_price, 1, open}
            : Bar{101, close_price, 97, close_price, 3, open};
        if (!accepted(book.stream_push_bar(whole), "bar")) return false;
    } else {
        for (int i = 0; i < prints; ++i) {
            const pineforge::TradeTick tick{open + 1 + i * 20'000, std::uint64_t(i + 1),
                                             prices[3 - prints + i], 1};
            if (!accepted(book.stream_push_tick(tick), "tick")) return false;
        }
        if (!before_close() || !accepted(book.stream_advance_time(end), "bar end")) return false;
    }
    if (next) {
        if (book.trade_count() != 0 || book.live_position_size() != held) {
            fail("at close, trades ") << book.trade_count() << "/0, position "
                                      << book.live_position_size() << '/' << held << '\n';
            return false;
        }
        const bool pushed = ticks
            ? book.stream_push_tick({end, 4, next_price, 1})
            : book.stream_push_bar({next_price, next_price, 99, 99, 2, end});
        if (!accepted(pushed, "next open")) return false;
    }

    // Both forms must produce the same trades and position before stream_end.
    const int trades = two ? 2 : (row.closed ? 1 : 0);
    const int exit_bar = book.signal + (next ? 1 : 0);
    // docs/pages/streaming.md: "an order that fills on the bar's close has the time of the bar's last trade."
    // expectation corrected: the end of the bar -> its last trade, because the fill pays that trade's price.
    const auto exit_time = next ? end : ticks ? last_print : open;
    const double price = next ? next_price : close_price;
    const int charged = limit ? row.fills : 0;
    const int signal_fills = row.fills - (two ? 2 : 1);
    bool ok = book.trade_count() == trades && book.fills.size() == std::size_t(row.fills)
        && book.points.size() == std::size_t(signal_fills);
    if (!ok) {
        fail("NOT COMPARED: trades ") << book.trade_count() << '/' << trades << ", fills "
            << book.fills.size() << '/' << row.fills << ", fills after warmup "
            << book.points.size() << '/' << signal_fills << ", position " << book.live_position_size()
            << '/' << side * row.remaining << ", count " << book.charged() << '/' << charged << '\n';
    } else {
        for (int i = 0; i < trades; ++i) {
            const auto trade = book.get_trade(i);
            const bool leg = row.call == Call::Limit || row.call == Call::Stop || row.call == Call::Trail;
            // Non-bracket rows close via strategy.close_all or strategy.close("A"/"B").
            const char* closer = leg ? "exit" : row.call == Call::All ? "Close position order"
                : i == 0 ? "Close entry(s) order A" : "Close entry(s) order B";
            const int units = two ? (i == 0 ? 4 : 2) : row.closed;
            const int entry_bar = next ? 1 : i;
            if (trade.entry_id != (i == 0 ? "A" : "B") || trade.exit_id != closer
                || trade.is_long != (side > 0) || trade.qty != units || trade.open_at_end
                || trade.entry_bar_index != entry_bar || trade.entry_price != entry_price
                || trade.exit_bar_index != exit_bar || trade.exit_price != price
                || trade.entry_time != warmup[entry_bar].timestamp || trade.exit_time != exit_time
                || trade.pnl != side * units * (price - entry_price) * 2
                || trade.exit_from_bracket != leg) {
                fail("trade ") << i << ": " << trade.entry_id << ' ' << trade.qty
                    << " at " << trade.entry_bar_index << '@' << trade.entry_price << " -> "
                    << trade.exit_id << ' ' << trade.exit_bar_index << '@' << trade.exit_price
                    << ", time " << trade.exit_time << '/' << exit_time
                    << ", expected " << units << " via " << closer << ' ' << exit_bar << '@' << price << '\n';
                ok = false;
            }
        }
        const int added = row.call == Call::Add ? side
            : row.call == Call::Reopen ? 2 * side : row.call == Call::Reverse ? -2 * side : 0;
        if (added) {
            const auto* entry = book.only_fill("new");
            // The script's open-trade accessor returns the chart bar's label.
            if (!entry || entry->opened != added || entry->price != close_price
                || entry->bar != book.signal || book.new_entry_time() != open) {
                fail("new entry, units ") << (entry ? entry->opened : missing) << '/' << added
                    << ", price " << (entry ? entry->price : missing) << '/' << close_price
                    << ", time " << book.new_entry_time() << '/' << open << '\n';
                ok = false;
            }
        }
        if (book.live_position_size() != side * row.remaining || book.charged() != charged) {
            fail("position ") << book.live_position_size() << '/' << side * row.remaining
                             << ", count " << book.charged() << '/' << charged << '\n';
            ok = false;
        }
        if (ticks) {
            const auto quote = next ? end : last_print;
            const auto kind = next ? NativePriceProvenance::ObservedPrint
                                   : NativePriceProvenance::AfterCalculationClose;
            for (const auto& point : book.points) {
                if (point.effective_time_ms != end || point.source_price_time_ms != quote
                    || point.provenance != kind) {
                    fail("execution time ") << point.effective_time_ms << '/' << end
                        << ", price time " << point.source_price_time_ms << '/' << quote
                        << ", provenance " << int(point.provenance) << '/' << int(kind) << '\n';
                    ok = false;
                }
            }
        }
    }
    return accepted(book.stream_end(false), "end") && ok;
}

} // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows)
        for (int side : {1, -1})
            for (int limit : {0, 3})
                for (int prints : {1, 3})
                    for (bool ticks : {false, true})
                        ok &= check(row, side, limit, prints, ticks);
    return ok ? 0 : 1;
}
