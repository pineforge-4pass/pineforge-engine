#pragma once

#include <pineforge/order_action.hpp>
#include <pineforge/cache_policy.hpp>
#include <pineforge/detail/output_column.hpp>
#include <pineforge/detail/pinned_bytes.hpp>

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
class ProjectedBook : public detail::OutputColumn<BookLot> {
public:
    // As with the vector overload, id views borrow the plays until removed.
    explicit ProjectedBook(std::size_t bytes = CacheDefaults::default_order_bytes) {
        reset(bytes,{},{});
    }
};

template<class Book, class Nothing, class Set, class Shrink>
void project_lots(Book& book, const BookPlay& play, const Nothing& nothing, Set set, Shrink shrink) {
    double units = play.units.signed_units;
    const auto take = [&](const auto& wanted) {
        for (std::size_t i = 0; i < book.size(); ++i) {
            if (units == 0.0) return;
            auto lot = book[i];
            if (lot.units == 0.0 || (lot.units > 0.0) == (units > 0.0) || !wanted(lot)) continue;
            const double rest = lot.units + units;
            const bool spent = nothing(rest);
            const bool kept = !spent && (rest > 0.0) == (lot.units > 0.0);
            lot.units = kept ? rest : 0.0;
            set(i,lot);
            units = spent || kept ? 0.0 : rest;
        }
    };
    if (play.close) take([&](const BookLot& lot) { return play.closes(lot); });
    take([](const BookLot&) { return true; });
    std::size_t dest = 0;
    for (std::size_t i = 0; i < book.size(); ++i) {
        const auto lot = book[i];
        if (lot.units == 0.0) continue;
        if (i != dest) set(dest,lot);
        ++dest;
    }
    if (dest != book.size()) shrink(dest);
    if (units != 0.0) book.push_back({play.id, units});
}

template<class Nothing>
void play_into_book(std::vector<BookLot>& book, const BookPlay& play, const Nothing& nothing) {
    project_lots(book,play,nothing,[&](auto i,auto row) { book[i] = row; },
        [&](auto size) { book.resize(size); });
}
template<class Nothing>
void play_into_book(ProjectedBook& book, const BookPlay& play, const Nothing& nothing) {
    project_lots(book,play,nothing,[&](auto i,auto row) { book.set(i,row); },
        [&](auto size) { book.shrink(size); });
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
    void set_order_cache_bytes(std::size_t bytes) {
        book().budget = bytes;
        book().account();
    }
    std::size_t resident_bytes() const noexcept {
        return book_ ? book_->plays.capacity()*sizeof(BookPlay) + book_->text : 0;
    }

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
        book().append(std::move(next));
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
        book().append(std::move(next));
    }

    // The book is the holding again after the last call so far.
    void restore(double held, double working, std::uint64_t last_call) {
        book().adjustment = held - working;
        book().restored_at = last_call;
        std::vector<BookPlay>().swap(book().plays);
        book().text = 0;
        book().pins.set(0);
    }

private:
    struct Book {
        double adjustment = 0.0;
        std::uint64_t restored_at = 0;
        std::vector<BookPlay> plays;
        std::size_t budget = CacheDefaults::default_order_bytes, text = 0;
        detail::PinnedBytes pins;

        Book() = default;
        Book(const Book& other)
            : adjustment(other.adjustment),restored_at(other.restored_at),
              plays(other.plays),budget(other.budget) {
            for (const auto& play : plays) text += detail::string_bytes(play.id);
            account();
        }
        void account() noexcept {
            pins.excess(plays.capacity()*sizeof(BookPlay) + text,budget);
        }
        // plays() lends a contiguous vector without I/O, so all its rows
        // stay pinned until restore. Count the actual allocated capacity.
        void append(BookPlay play) {
            plays.push_back(std::move(play));
            text += detail::string_bytes(plays.back().id);
            account();
        }
    };

    Book& book() {
        if (!book_) book_ = std::make_unique<Book>();
        return *book_;
    }
    void keep_play(BookPlay previous) {
        if (plays_as_ordered(previous.call)) book().append(std::move(previous));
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
