#pragma once

#include <pineforge/detail/list_limits.hpp>
#include <pineforge/run_failure.hpp>

#include <cstddef>
#include <cstdint>

namespace pineforge {

// A configured map's first refused DISTINCT insertion. Counts are owned by
// the map; replacing a key never reaches this exception.
class MapCapacityError : public coded<std::runtime_error> {
public:
    MapCapacityError(std::uint64_t maximum, std::uint64_t current, std::int64_t bar);
    static constexpr DiagnosticCode diagnostic = DiagnosticCode::capacity;
    // Published v1 exception payload.
    static constexpr const char* code = "RE10070";
    const std::uint64_t maxSize;
    const std::uint64_t currSize;
    const std::int64_t bar_index;

    RunFailureValue numeric_failure() const {
        return make_numeric_run_failure(RunFailureCode::pine_map_capacity_exceeded,
            {{"code", diagnostic}, {"maxSize", maxSize}, {"currSize", currSize},
             {"bar_index", bar_index}});
    }
};

namespace detail {

[[noreturn]] void map_capacity_error(std::uint64_t maximum, std::uint64_t current);

// Borrowed call context, never durable state. Native callbacks use their own
// engine's live bar index; a Pine evaluation selects its installed TA context.
// Scope restoration prevents a nested engine from borrowing its parent's bar.
struct MapBarContext {
    const int* native_bar = nullptr;
    bool use_ambient_context = true;
};

MapBarContext push_map_bar_context(const int* native_bar) noexcept;
void restore_map_bar_context(MapBarContext previous) noexcept;

class MapBarContextScope {
public:
    // nullptr selects Pine context while retaining the native fallback.
    explicit MapBarContextScope(const int* native_bar = nullptr) noexcept
        : previous_(push_map_bar_context(native_bar)) {}
    MapBarContextScope(const MapBarContextScope&) = delete;
    MapBarContextScope& operator=(const MapBarContextScope&) = delete;
    ~MapBarContextScope() { restore_map_bar_context(previous_); }

private:
    MapBarContext previous_;
};

} // namespace detail
} // namespace pineforge
