// A working order keeps its place across a copy. A later change affects
// only that book. Each lot's working exit prices have their own places.
#include "l8d_twin_support.hpp"
#include "../src/source/order_link_run.hpp"

#include <algorithm>
#include <cstdio>
#include <vector>

namespace pineforge::source {
struct OrderLinkTest {
    static void copy(const OrderLink& from, OrderLink& to) {
        to.restore(from.snapshot());
    }
};
}  // namespace pineforge::source

namespace {
using namespace pineforge;
using namespace pineforge::l8d_test;
int failed = 0;
#define CHECK(value) do { if (!(value)) { ++failed; \
    std::fprintf(stderr, "FAIL %d: %s\n", __LINE__, #value); } } while (false)

class Book final : public source::L4dPineHost {
public:
    Book() {
        configure_pine_strategy(fixed_config(10000, 1, 10));
        syminfo_.mintick = syminfo_.qty_step = qty_step_ = 1;
        initial_capital_ = config_.initial_capital;
        reset();
    }
    void reset() {
        reset_run_state();
        link_.begin();
    }
    void on_source_bar(const Bar&) override {}
    using L4dPineHost::standing_place;

    template<class Calls>
    void step(Calls calls) {
        bar_index_ = ++source_bar_index_;
        current_bar_ = point(100, 60'000LL * (bar_index_ + 1));
        link_.bar({100, 100, 100, 100, current_bar_.timestamp, bar_index_, 0},
                  [&](const source::OrderLink::Piece&, bool) {
                      calls();
                      ++source_callback_count_;
                  });
        update_equity_extremes();
    }
    void copy_to(Book& copy) const {
        source::OrderLinkTest::copy(link_, copy.link_);
    }
    void check_order(bool buy, double units, double stop) {
        const auto rows = pending_rows(this);
        CHECK(rows.size() == 1);
        const auto* row = find(rows, "R");
        CHECK(row && row->is_long == buy && row->qty == units && row->stop_price == stop);
        // expectation corrected: predecessor incarnation -> 0, because the working order no longer stores a replacement receipt.
        CHECK(row && row->replaced_order_incarnation == 0);
        CHECK(row && row->created_by_same_id_replacement == 0);
    }

    std::vector<std::uint64_t> exit_places(double source::OrderLink::StandingOrder::*price,
                                           double level) const {
        std::vector<std::uint64_t> places;
        link_.standing_orders([&](const auto& row) {
            if (row.id == "X" && row.*price == level) {
                CHECK(row.place != 0 && row.units == 1);
                places.push_back(row.place);
            }
            return true;
        });
        std::sort(places.begin(), places.end());
        CHECK(places.size() == 2 && places.front() < places.back());
        return places;
    }
};

void copy_reset_and_replacement() {
    Book original, copy;
    original.step([&] { original.strategy_order("R", true, 1, missing, 110); });
    const auto first = original.standing_place("R");
    original.step([&] { original.strategy_order("R", true, 2, missing, 115); });
    // expectation corrected: same place -> later place, because changing a resting stop sends it to the back.
    const auto revised = original.standing_place("R");
    CHECK(first && revised > first);
    original.copy_to(copy);
    CHECK(copy.standing_place("R") == revised);
    CHECK(copy.broker_state_hash() == original.broker_state_hash());
    copy.check_order(true, 2, 115);
    copy.step([&] {
        copy.strategy_cancel("R");
        copy.strategy_order("R", false, 1, missing, 90);
    });
    CHECK(copy.standing_place("R") > revised);
    copy.check_order(false, 1, 90);
    CHECK(original.standing_place("R") == revised);
    original.check_order(true, 2, 115);

    copy.reset();
    CHECK(copy.pending_order_count() == 0);
    copy.step([&] { copy.strategy_order("R", true, 1, missing, 110); });
    CHECK(copy.standing_place("R") == first);
    copy.check_order(true, 1, 110);
}

void exit_primary_and_extra_identity() {
    Book book;
    const auto enter = [&] { book.strategy_entry("E", true, missing, missing, 2); };
    book.step(enter);
    book.step(enter);
    book.step([&] {
        CHECK(book.live_position_size() == 4);
        const auto bracket = [&](double limit) {
            book.strategy_exit("X", "E", limit, 80, missing, missing, missing, missing, "", 1);
        };
        using Row = source::OrderLink::StandingOrder;
        // Each two-unit lot gives one unit to each price of its bracket.
        bracket(120);
        const auto limits = book.exit_places(&Row::limit, 120);
        const auto stops = book.exit_places(&Row::stop, 80);
        bracket(120);
        CHECK(book.exit_places(&Row::limit, 120) == limits);
        CHECK(book.exit_places(&Row::stop, 80) == stops);
        // Only the two changed prices go to the back.
        bracket(125);
        const auto moved = book.exit_places(&Row::limit, 125);
        CHECK(book.exit_places(&Row::stop, 80) == stops);
        CHECK(!moved.empty() && !limits.empty() && !stops.empty()
              && moved.front() > std::max(limits.back(), stops.back()));
    });
}
}  // namespace

int main() {
    copy_reset_and_replacement();
    exit_primary_and_extra_identity();
    return failed ? 1 : 0;
}
