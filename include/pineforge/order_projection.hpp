#pragma once

#include <pineforge/order_action.hpp>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pineforge::order_action {

// The units one market call plays into the book of its calculation: a buy
// is positive, a sell negative. A close takes the lots of its id first, or
// the one lot it is bound to. A lot is named by the order that opened it.
struct BookPlay {
    std::uint64_t call = 0;
    Transact units{0.0};
    bool close = false;
    std::string id{};
    std::uint64_t lot = 0;

    template<class Lot>
    bool closes(const Lot& other) const { return other.id == id && (lot == 0 || other.lot == lot); }
};

struct BookLot {
    std::string_view id;
    double units;
    std::uint64_t lot = 0;
};

// Play one call into the book. It takes lots of the other side, oldest
// first; what is left opens a lot. nothing(rest): no whole step is left.
template<class Nothing>
void play_into_book(std::vector<BookLot>& book, const BookPlay& play, const Nothing& nothing) {
    double units = play.units.signed_units;
    const auto take = [&](const auto& wanted) {
        for (auto& lot : book) {
            if (units == 0.0) return;
            if (lot.units == 0.0 || (lot.units > 0.0) == (units > 0.0) || !wanted(lot)) continue;
            const double rest = lot.units + units;
            const bool spent = nothing(rest);
            const bool kept = !spent && (rest > 0.0) == (lot.units > 0.0);
            lot.units = kept ? rest : 0.0;
            units = spent || kept ? 0.0 : rest;
        }
    };
    if (play.close) take([&](const BookLot& lot) { return play.closes(lot); });
    take([](const BookLot&) { return true; });
    book.erase(std::remove_if(book.begin(), book.end(),
        [](const BookLot& lot) { return lot.units == 0.0; }), book.end());
    if (units != 0.0) book.push_back({play.id, units});
}

// What a calculation's book holds beside the orders that still work.
//
// Every market order is played into the book at its call. The working
// orders repeat those plays, except where a later call replaced one: what
// the older order had played stays, and a call that corrects it plays only
// the change of its size, as a buy when it grows and as a sell when it
// shrinks. A successful cancel puts the book back to the open lots, even
// when other orders are still waiting to execute.
class PositionProjection {
public:
    PositionProjection() noexcept = default;
    PositionProjection(const PositionProjection& other)
        : book_(other.book_ ? std::make_unique<Book>(*other.book_) : nullptr) {}
    PositionProjection(PositionProjection&&) noexcept = default;
    PositionProjection& operator=(PositionProjection other) noexcept {
        book_ = std::move(other.book_);
        return *this;
    }

    double position(double working) const noexcept { return working + adjustment(); }
    double adjustment() const noexcept { return book_ ? book_->adjustment : 0.0; }
    std::uint64_t restored_at() const noexcept { return book_ ? book_->restored_at : 0; }

    // The plays that differ from the order working for their call, or that
    // have no order any more.
    const std::vector<BookPlay>& plays() const noexcept {
        static const std::vector<BookPlay> none;
        return book_ ? book_->plays : none;
    }

    // Does the order of this call still stand for its own play?
    bool plays_as_ordered(std::uint64_t call) const noexcept {
        return call > restored_at() && std::none_of(plays().begin(), plays().end(),
            [&](const BookPlay& play) { return play.call == call; });
    }

    static double replacement_change(Transact previous, Transact next) noexcept {
        const double whole = std::abs(next.signed_units) - std::abs(previous.signed_units);
        const double tail = std::copysign(1.0, next.signed_units) * next.roundoff
            - std::copysign(1.0, previous.signed_units) * previous.roundoff;
        return whole + tail;
    }

    // The next call corrects the previous one.
    void replace(BookPlay previous, BookPlay next) {
        const double change = replacement_change(previous.units, next.units);
        const double signed_change = (next.units.signed_units - previous.units.signed_units)
            + (next.units.roundoff - previous.units.roundoff);
        keep_play(std::move(previous));
        book().adjustment += change - signed_change;
        next.units = {change};
        book().plays.push_back(std::move(next));
    }

    // The previous order goes; what it played stays.
    void keep(BookPlay previous) {
        auto& adjustment = book().adjustment;
        adjustment = (previous.units.signed_units + adjustment) + previous.units.roundoff;
        keep_play(std::move(previous));
    }

    // The previous order is made again with other units and a new number.
    // What it had played stays, and the new order plays nothing.
    void make_again(BookPlay previous, BookPlay next) {
        const double before = previous.units.signed_units + previous.units.roundoff;
        const double now = next.units.signed_units + next.units.roundoff;
        keep_play(std::move(previous));
        book().adjustment += before - now;
        next.units = {0.0};
        book().plays.push_back(std::move(next));
    }

    // The book is the holding again after the last call so far.
    void restore(double held, double working, std::uint64_t last_call) {
        book().adjustment = held - working;
        book().restored_at = last_call;
        book().plays.clear();
    }

private:
    struct Book {
        double adjustment = 0.0;
        std::uint64_t restored_at = 0;
        std::vector<BookPlay> plays;
    };

    Book& book() {
        if (!book_) book_ = std::make_unique<Book>();
        return *book_;
    }
    void keep_play(BookPlay previous) {
        if (plays_as_ordered(previous.call)) book().plays.push_back(std::move(previous));
    }

    // Empty while no order was replaced or cancelled. One word, so the
    // published host layout stays the same.
    std::unique_ptr<Book> book_;
};
static_assert(sizeof(PositionProjection) == sizeof(double));

// An amendment that fails its price check can leave the original
// instruction working. Its shape is independent of side and level.
struct PriceFields {
    bool limit;
    bool stop;

    bool matches(PriceFields other) const noexcept {
        return limit == other.limit && stop == other.stop;
    }
};

} // namespace pineforge::order_action
