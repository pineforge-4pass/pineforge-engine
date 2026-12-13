#include "entry_amount_fixture.hpp"

#include <iostream>
#include <variant>

namespace {
using namespace entry_amount;
constexpr int rounds = 8;

template<class Tag, auto Member>
struct Access { friend auto access(Tag) { return Member; } };
struct Archive { friend auto access(Archive); };
template struct Access<Archive, &source::PineExecutionAdapter::settled_bracket_families_>;
struct Families { friend auto access(Families); };
template struct Access<Families, &source::PineExecutionAdapter::bracket_families_>;

class Book : public Host {
public:
    Book() : Host(Amount::Fixed) { fixture_retain_all_events(); }

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar % 3 == 0) {
            if (last_bar) {
                // The first sweep after the buy filled can retire the old stop.
                samples.push_back({adapter_.retirement_population().retired_exit_rows,
                                   (adapter_.*access(Families{})).size(),
                                   (adapter_.*access(Archive{})).size()});
            }
            if (last_bar == 3 * rounds) strategy_close_all();
            else strategy_entry("S", false, missing, missing, 3);
        }
        if (last_bar % 3 != 1 || last_bar > 3 * rounds) return;

        // All prices and sizes are derived. From -3 the first buy orders 5;
        // repeating it orders 2, correcting the book from +2 to -1.
        strategy_entry("B", true, missing, missing, 2);
        strategy_entry("B", true, missing, missing, 2);
        const auto id = "stop" + std::to_string(last_bar);
        strategy_exit(id, "S", missing, 110, missing, missing, missing, 100, {}, 1);
        for (const auto& row : adapter_.fixture_pending_snapshots())
            if (row.staged && row.snapshot.source_id == id && row.snapshot.bracket_origin.incarnation)
                ++queued;

        // The new buy orders 1 + 5. Its correction of 6 - 2 crosses flat.
        strategy_entry("B", true, missing, missing, 5);
        no::RequestHandle stop{};
        for (const auto& row : native_events(cursor_)) {
            cursor_ = row.ordinal;
            if (!row.command) continue;
            if (const auto* a = std::get_if<no::AcceptedEvent>(&*row.command);
                a && a->request().label == id) stop = a->handle();
            if (const auto* c = std::get_if<no::CancelledEvent>(&*row.command);
                c && stop.incarnation && c->handle() == stop) ++cancelled;
        }
    }

    struct Sample { std::size_t retired, active, archived; };
    std::vector<Sample> samples;
    int queued = 0, cancelled = 0;
protected:
    std::uint64_t cursor_ = 0;
};

// The same order has no working leg, but a late cancel can still ask for
// its one historical outcome. A second cancel must find nothing.
class LateCancel final : public Book {
public:
    void on_source_bar(const Bar& bar) override {
        Book::on_source_bar(bar);
        if (last_bar != 3) return;
        for (auto& count : outcomes) {
            strategy_exit_cancel_bracket("stop1", "S");
            for (const auto& row : native_events(cursor_)) {
                cursor_ = row.ordinal;
                if (row.command && std::holds_alternative<no::NotWorkingEvent>(*row.command))
                    ++count;
            }
        }
    }
    int outcomes[2]{};
};

bool check_trades(const Book& book) {
    if (book.trade_count() != 2 * rounds) {
        std::cerr << "FAIL trades NOT COMPARED: rows " << book.trade_count() << '/' << 2 * rounds << '\n';
        return false;
    }
    for (int i = 0; i < 2 * rounds; ++i) {
        const auto t = book.get_trade(i);
        const bool buy = i % 2 != 0;
        const int start = 3 * (i / 2) + (buy ? 2 : 1);
        const int end = start + (buy ? 2 : 1);
        const char* from = buy ? "B" : "S";
        const char* to = !buy ? "B" : i == 2 * rounds - 1 ? "__close__" : "S";
        if (t.entry_id == from && t.exit_id == to && t.is_long == buy && t.qty == 3
            && t.entry_bar_index == start && t.exit_bar_index == end
            && t.entry_price == 100 && t.exit_price == 100 && t.pnl == 0
            && !t.exit_from_bracket && !t.open_at_end) continue;
        std::cerr << "FAIL trade " << i << ": expected " << from << " -> " << to
                  << " bars " << start << '/' << end << " qty 3 at 100/100, got "
                  << t.entry_id << " -> " << t.exit_id << " bars " << t.entry_bar_index
                  << '/' << t.exit_bar_index << " qty " << t.qty << " at " << t.entry_price
                  << '/' << t.exit_price << " pnl " << t.pnl << " bracket " << t.exit_from_bracket
                  << " open " << t.open_at_end << '\n';
        return false;
    }
    std::cout << "PASS trades: " << 2 * rounds << " closed rows\n";
    return true;
}
} // namespace

int main() {
    Book book;
    std::vector<Bar> bars;
    for (int i = 0; i <= 3 * rounds + 1; ++i) bars.push_back(flat(i, 100));
    if (!book.completed(bars) || book.samples.size() != rounds || book.queued != rounds
        || book.cancelled != rounds || book.live_position_size() != 0) {
        std::cerr << "NOT COMPARED: last bar " << book.last_bar << '/' << bars.size() - 1
                  << " error '" << book.last_error() << "'/'' rounds " << book.samples.size()
                  << '/' << rounds << " queued " << book.queued << '/' << rounds << " cancelled "
                  << book.cancelled << '/' << rounds << " position " << book.live_position_size() << "/0\n";
        return 2;
    }
    bool ok = check_trades(book);
    for (int i = 0; i < rounds; ++i) {
        const auto& s = book.samples[i];
        if (s.retired || s.active || s.archived) {
            std::cerr << (s.retired ? "NOT COMPARED" : "FAIL") << " round " << i + 1
                      << ": retired exit rows " << s.retired << "/0 active families " << s.active
                      << "/0 archived families " << s.archived << "/0\n";
            ok = false;
        }
    }
    LateCancel late;
    bars.resize(4);
    if (!late.completed(bars) || late.queued != 1 || late.cancelled != 1) {
        std::cerr << "NOT COMPARED late cancel: last bar " << late.last_bar << "/3 error '"
                  << late.last_error() << "'/'' queued " << late.queued << "/1 cancelled "
                  << late.cancelled << "/1\n";
        return 2;
    }
    if (late.outcomes[0] != 1 || late.outcomes[1] != 0) {
        std::cerr << "FAIL late cancel: outcomes " << late.outcomes[0] << "/1 then "
                  << late.outcomes[1] << "/0\n";
        ok = false;
    }
    return ok ? 0 : 1;
}
