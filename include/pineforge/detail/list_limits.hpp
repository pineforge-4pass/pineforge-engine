#pragma once

#include <cstddef>
#include <cstdint>

namespace pineforge::detail {

// How far one kind of a program's own lists may grow.
struct ListLimit {
    std::int64_t chosen = -1;  // by the caller: a number, 0 for no bound, -1 for no choice
    std::uint64_t usual = 0;   // without a choice: the default of the kind of host, 0 for none

    // The bound in force, 0 for none.
    constexpr std::uint64_t maximum() const noexcept {
        return chosen < 0 ? usual : static_cast<std::uint64_t>(chosen);
    }
    // A state hash names a bound only when it isn't the default.
    constexpr bool named() const noexcept { return maximum() != usual; }
};

struct ListLimits {
    ListLimit array, matrix, map;

    // What the caller chose, without the defaults of the host it was read from.
    constexpr ListLimits choices() const noexcept {
        return {{array.chosen}, {matrix.chosen}, {map.chosen}};
    }

    // The fields of a state hash: each bound that isn't the default, by name.
    template <class Fold> void fold(Fold& f) const {
        const auto one = [&f](const char* name, const ListLimit& limit) {
            if (limit.named()) { f.s(name); f.u(limit.maximum()); }
        };
        one("map-pair-limit/v1", map);
        one("array-element-limit/v1", array);
        one("matrix-element-limit/v1", matrix);
    }
};

// The bounds in force on this thread: a run's own during its calls. Between
// them they are what the caller chose for the hosts it makes next.
const ListLimits& list_limits() noexcept;
const ListLimits* exchange_list_limits(const ListLimits* run) noexcept;

// What a host takes at its birth.
ListLimits newborn_list_limits() noexcept;
// Puts the defaults of a host beside the caller's choices, for the lists that
// the rest of its constructor makes. They end with the next birth, the next
// call of a run or the caller's next choice.
void show_list_defaults(const ListLimits& host) noexcept;

// The caller's choice for one kind. NULL takes it back.
int set_list_limit_checked(ListLimit ListLimits::*kind, const char* refusal,
                           const std::int64_t* maximum,
                           char* error, std::size_t capacity) noexcept;

// The limits have to outlive the scope.
class ListLimitsScope {
public:
    explicit ListLimitsScope(const ListLimits& limits) noexcept
        : previous_(exchange_list_limits(&limits)) {}
    explicit ListLimitsScope(ListLimits&&) = delete;
    ListLimitsScope(const ListLimitsScope&) = delete;
    ListLimitsScope& operator=(const ListLimitsScope&) = delete;
    ~ListLimitsScope() { exchange_list_limits(previous_); }

private:
    const ListLimits* previous_;
};

} // namespace pineforge::detail
