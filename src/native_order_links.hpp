#pragma once

#include <pineforge/detail/live_memory.hpp>
#include <pineforge/native_order.hpp>

#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <set>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace pineforge::detail {

// What each order of the book hangs on: the order it waits for, or the lots it
// closes. It lies beside the rows, so that a fill finds its own children and
// closes and reads no other row, and it is sorted like the queue. Every change
// of a row goes through change().
class BookLinks {
public:
    enum class Kind : std::uint64_t {
        None,
        Child,     // waits for the fill of the order `owner`
        Opening,   // closes the lots that the order `owner` opened
        Position,  // closes the whole position
        Several,   // closes the lots of several openings
        Resting,   // a close at a price that has no position yet
        Roster,    // closes the lots of a roster
    };
    struct Link {
        Kind kind = Kind::None;
        std::uint64_t owner = 0;     // the order it hangs on, or a resting close's group
        std::uint64_t priority = 0;  // its own place in the queue
        std::uint64_t order = 0;     // its own number

        friend bool operator<(const Link& left, const Link& right) noexcept {
            return std::tie(left.kind, left.owner, left.priority)
                < std::tie(right.kind, right.owner, right.priority);
        }
    };

    static Link of(const native_order::LiveRequest& row) noexcept {
        const auto on = [&](Kind kind, std::uint64_t owner = 0) {
            return Link{kind, owner, row.priority(), row.handle().incarnation};
        };
        if (const auto* wait = std::get_if<native_order::Wait>(&row.authority))
            return on(Kind::Child, wait->parent.incarnation);
        if (const auto* close = std::get_if<native_order::OpeningClose>(&row.authority))
            return on(Kind::Opening, close->opening.incarnation);
        if (std::holds_alternative<native_order::BookClose>(row.authority)) return on(Kind::Position);
        if (std::holds_alternative<native_order::OpeningsClose>(row.authority)) return on(Kind::Several);
        if (std::holds_alternative<native_order::CohortClose>(row.authority)) return on(Kind::Roster);
        if (std::holds_alternative<native_order::UnboundBookClose>(row.authority)
            && !std::holds_alternative<native_order::Market>(row.request().trigger)) {
            const auto* member = row.request().group_member();
            return on(Kind::Resting, member ? member->group : 0);
        }
        return {};
    }

    // Room for one more link beside the one a prepared change may still take.
    // After it change() needs no memory, so it can stand behind the last check.
    void reserve() {
        while (spares_ < 2) {
            Rows one;
            one.emplace();
            spare_[spares_++] = one.extract(one.begin());
        }
    }

    void change(const Link& before, const Link& after) noexcept {
        if (!(before < after) && !(after < before)) return;
        Rows::node_type node;
        if (before.kind != Kind::None) node = rows_.extract(before);
        assert(before.kind == Kind::None || node);
        if (after.kind != Kind::None) {
            if (!node) node = std::move(spare_[--spares_]);
            node.value() = after;
            rows_.insert(std::move(node));
        } else if (node && spares_ != spare_.size()) {
            spare_[spares_++] = std::move(node);
        }
    }
    // A row that comes has no before, one that goes no after.
    void change(const native_order::LiveRequest* before,
                const native_order::LiveRequest* after) noexcept {
        change(before ? of(*before) : Link{}, after ? of(*after) : Link{});
    }
    // A row that `edit` changes in its place.
    template <class Edit>
    void change(native_order::LiveRequest& row, Edit&& edit) noexcept {
        const auto before = of(row);
        edit();
        change(before, of(row));
    }

    // Visits what hangs on `owner` in the order of the queue, until `visit`
    // answers false.
    template <class Visit>
    void each(Kind kind, std::uint64_t owner, Visit&& visit) const {
        for (auto at = rows_.lower_bound({kind, owner, 0, 0});
             at != rows_.end() && at->kind == kind && at->owner == owner; ++at) {
            ++looked_at;
            if (!visit(*at)) return;
        }
    }

    // Which lots a position has: the sum of their marks, a lot's number mixed
    // so that other lots give another sum.
    static std::uint64_t mark(std::uint64_t lot) noexcept {
        lot = (lot ^ (lot >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
        lot = (lot ^ (lot >> 27)) * UINT64_C(0x94d049bb133111eb);
        return lot ^ (lot >> 31);
    }

    // Visits the closes that a fill can have ended. Of the lots a close asks
    // only whether its openings still have one. So these are the closes on an
    // opening that lost a lot, and those on several openings. It can be any
    // bound close when the position is another one, or when the lots that
    // stand are not those that the last fill left and this one changed: a host
    // can take out lots by itself.
    template <class Delivery, class Visit>
    void ended(const native_order::ExecutionAppliedEvent& fill, const Delivery& delivery,
               std::uint64_t standing, Visit&& visit) {
        const auto gone = [&](std::size_t i) { return delivery.fill.taken[i].remaining == 0; };
        auto expected = lots_ + mark(fill.opened_lot_incarnation);
        for (std::size_t i = 0; i < delivery.taken.size(); ++i)
            if (gone(i)) expected -= mark(delivery.taken[i].incarnation);
        if (fill.cycle_before != cycle_ || fill.cycle_after != cycle_ || expected != standing) {
            ask_all(Kind::Opening, Kind::Several);
        } else {
            ask(Kind::Several, 0);
            for (std::size_t i = 0; i < delivery.taken.size(); ++i)
                if (gone(i)) ask(Kind::Opening, delivery.taken[i].incarnation);
        }
        cycle_ = fill.cycle_after;
        lots_ = standing;
        visit_asked(visit);
    }
    // Visits every order of these kinds in the order of the queue.
    template <class Visit>
    void all(Kind first, Kind last, Visit&& visit) {
        ask_all(first, last);
        visit_asked(visit);
    }

    // The bytes for so many orders, for the plan of the run's memory. A node
    // holds its link, three pointers and a colour, behind the block's head. The
    // closes to be asked can be all of them, in a list that has grown and
    // still has its old copy.
    static constexpr std::size_t bytes(std::size_t orders) noexcept {
        constexpr std::size_t node = LiveMemory::head_bytes + 4 * sizeof(void*) + sizeof(Link);
        return sizeof(BookLinks) + (orders + kSpares) * node
            + 2 * LiveMemory::head_bytes + 3 * orders * sizeof(Asked::value_type);
    }

    // Rows of the book looked at, here or in a walk over all of them, and rows
    // read back from the work file. Tests read them; nothing is decided by them.
    mutable std::uint64_t looked_at = 0, read_back = 0;

private:
    using Rows = std::set<Link, std::less<Link>, Live<Link>>;
    using Place = std::pair<std::uint64_t, std::uint64_t>;  // in the queue, and the number
    using Asked = std::vector<Place, Live<Place>>;
    static constexpr std::size_t kSpares = 64;

    void ask(Kind kind, std::uint64_t owner) {
        each(kind, owner, [&](const Link& close) {
            asked_.push_back({close.priority, close.order});
            return true;
        });
    }
    void ask_all(Kind first, Kind last) {
        for (auto at = rows_.lower_bound({first, 0, 0, 0});
             at != rows_.end() && at->kind <= last; ++at) {
            ++looked_at;
            asked_.push_back({at->priority, at->order});
        }
    }
    // Each once, in the order of the queue.
    template <class Visit>
    void visit_asked(Visit& visit) {
        auto asked = std::exchange(asked_, {});
        std::sort(asked.begin(), asked.end());
        asked.erase(std::unique(asked.begin(), asked.end()), asked.end());
        for (const auto& close : asked) visit(close.second);
        asked.clear();
        asked_ = std::move(asked);
    }

    Rows rows_;
    Asked asked_;
    // The position as the last fill left it.
    std::int64_t cycle_ = 0;
    std::uint64_t lots_ = 0;
    // Nodes of links that are gone, for the next ones: once warm, an order
    // that comes and goes takes no new memory.
    std::array<Rows::node_type, kSpares> spare_;
    std::size_t spares_ = 0;
};

}  // namespace pineforge::detail
