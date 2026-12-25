/*
 * selected_window_plan_c.cpp - the C bridge to the selected primary planner.
 * include/pineforge/selected_window_plan.h holds the contract and
 * include/pineforge/selected_window_plan.hpp the planner's.
 *
 * The bridge only moves values across the boundary. It validates the
 * descriptors, copies the five request strings into a SelectedPlanRequest, reads
 * the caller's pf_bar_t rows in place as pineforge::Bar (the c_abi.cpp
 * convention; no row is copied), calls the planner once and
 * maps the plan into a local, zeroed result that is committed to the caller with
 * one whole assignment. It keeps no state, constructs no strategy or engine,
 * calls no host or library callback and repeats no calendar, count or hash
 * logic. It is compiled only into the standalone window-plan shared
 * library, which links the kernel archive and no object of the source layer: this
 * file is in neither PINEFORGE_KERNEL_SOURCES nor libpineforge.a, so no existing
 * artifact gains a symbol.
 *
 * A compiled strategy counts the bars of a chart of several days by the trading
 * dates of its market. The kernel does not know that rule, so the bridge lends it
 * to the planner: source/counted_dates.hpp, the same text the run compiles.
 */

#include <pineforge/selected_window_plan.h>
#include <pineforge/selected_window_plan.hpp>

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/session_time.hpp>

#include "engine_internal.hpp"
#include "source/counted_dates.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <utility>

/* ── Layout ─────────────────────────────────────────────────────── */

/* pf_bar_t is read in place as pineforge::Bar, the convention every feed setter
 * in c_abi.cpp uses. The two are asserted layout-identical here as well, so this
 * library does not lean on that file's asserts, and against the documented
 * layout itself: five doubles, then the int64 timestamp. */
static_assert(sizeof(pf_bar_t) == sizeof(pineforge::Bar),
              "pf_bar_t / pineforge::Bar size mismatch");
static_assert(alignof(pf_bar_t) == alignof(pineforge::Bar),
              "pf_bar_t / pineforge::Bar alignment mismatch");
static_assert(offsetof(pf_bar_t, open) == offsetof(pineforge::Bar, open),
              "pf_bar_t::open offset mismatch");
static_assert(offsetof(pf_bar_t, high) == offsetof(pineforge::Bar, high),
              "pf_bar_t::high offset mismatch");
static_assert(offsetof(pf_bar_t, low) == offsetof(pineforge::Bar, low),
              "pf_bar_t::low offset mismatch");
static_assert(offsetof(pf_bar_t, close) == offsetof(pineforge::Bar, close),
              "pf_bar_t::close offset mismatch");
static_assert(offsetof(pf_bar_t, volume) == offsetof(pineforge::Bar, volume),
              "pf_bar_t::volume offset mismatch");
static_assert(offsetof(pf_bar_t, timestamp) == offsetof(pineforge::Bar, timestamp),
              "pf_bar_t::timestamp offset mismatch");
static_assert(sizeof(double) == 8 && sizeof(std::int64_t) == 8,
              "pf_bar_t is five 8-byte doubles then an 8-byte timestamp");
static_assert(sizeof(pf_bar_t) == 48, "pf_bar_t size moved");
static_assert(offsetof(pf_bar_t, open) == 0 && offsetof(pf_bar_t, high) == 8
                  && offsetof(pf_bar_t, low) == 16 && offsetof(pf_bar_t, close) == 24
                  && offsetof(pf_bar_t, volume) == 32 && offsetof(pf_bar_t, timestamp) == 40,
              "pf_bar_t field offsets moved");

/* The frozen 64-bit layout of the descriptors. The executed C, C++ and
 * ctypes layout assertions are separate (tests/test_selected_window_plan_c.cpp). */
#if UINTPTR_MAX == 0xFFFFFFFFFFFFFFFFu
static_assert(sizeof(pf_selected_plan_days_v1) == 80,
              "pf_selected_plan_days_v1 size moved");
static_assert(sizeof(pf_selected_plan_request_v1) == 80,
              "pf_selected_plan_request_v1 size moved");
static_assert(offsetof(pf_selected_plan_request_v1, input_tf) == 40,
              "pf_selected_plan_request_v1::input_tf offset moved");
static_assert(sizeof(pf_selected_plan_result_v1) == 248,
              "pf_selected_plan_result_v1 size moved");
static_assert(offsetof(pf_selected_plan_result_v1, present_mask) == 200,
              "pf_selected_plan_result_v1::present_mask offset moved");
static_assert(offsetof(pf_selected_plan_result_v1, option) == 216,
              "pf_selected_plan_result_v1::option offset moved");
#endif
static_assert(sizeof(pf_selected_plan_result_v1::option) == 32,
              "pf_selected_plan_result_v1::option must be 32 bytes");

namespace {

constexpr std::uint32_t kVersion = 1;
constexpr std::size_t kOptionCapacity = sizeof(pf_selected_plan_result_v1::option);

/* ── Descriptors ────────────────────────────────────────────────── */

/* Only reads the caller's output header; nothing is written before the result
 * is whole. */
bool output_header_valid(const pf_selected_plan_result_v1* out) noexcept {
    return out != nullptr
        && out->struct_size == sizeof(pf_selected_plan_result_v1)
        && out->version == kVersion;
}

bool request_valid(const pf_selected_plan_request_v1* request) noexcept {
    return request != nullptr
        && request->struct_size == sizeof(pf_selected_plan_request_v1)
        && request->version == kVersion
        && request->feed_tolerant <= 1u
        && request->input_tf != nullptr
        && request->script_tf != nullptr
        && request->chart_timezone != nullptr
        && request->engine_timezone != nullptr
        && request->session != nullptr;
}

/* The count must be representable as a size_t (always true on LP64, where the
 * round trip below is the identity). */
bool row_count_of(std::uint64_t count, std::size_t& rows) noexcept {
    rows = static_cast<std::size_t>(count);
    return static_cast<std::uint64_t>(rows) == count;
}

/* String conversion: each NUL-terminated string is copied into the C++ request.
 * An allocation failure propagates as std::bad_alloc. */
pineforge::SelectedPlanRequest planner_request_of(const pf_selected_plan_request_v1& request) {
    pineforge::SelectedPlanRequest planner{};
    planner.start_ms = request.start_ms;
    planner.end_ms = request.end_ms;
    planner.fed_start_ms = request.fed_start_ms;
    planner.preroll_bars = request.preroll_bars;
    planner.input_tf = request.input_tf;
    planner.script_tf = request.script_tf;
    planner.chart_timezone = request.chart_timezone;
    planner.engine_timezone = request.engine_timezone;
    planner.session = request.session;
    planner.feed_tolerant = request.feed_tolerant != 0u;
    planner.restart_periods_each_year = true;  /* as a compiled strategy's run counts */
    planner.hours_alone = true;                /* and as it takes its rows */
    return planner;
}

/* ── The market's days ──────────────────────────────────────────── */

template <class T>
bool array_valid(const T* values, std::uint64_t count) noexcept {
    std::size_t held = 0;
    return (values != nullptr || count == 0) && row_count_of(count, held);
}

/* What the setters of a strategy refuse one by one. */
bool days_valid(const pf_selected_plan_days_v1* days) noexcept {
    if (days == nullptr || days->struct_size != sizeof(pf_selected_plan_days_v1)
        || days->version != kVersion || days->symbol_type == nullptr
        || !array_valid(days->holidays, days->holiday_count)
        || !array_valid(days->corrections, days->correction_count)
        || !array_valid(days->trading_days, days->trading_day_count)
        || !array_valid(days->security_rows, days->security_row_count)) return false;
    for (std::uint64_t i = 0; i < days->holiday_count; ++i)
        if (!pineforge::valid_session_date(days->holidays[i])) return false;
    for (std::uint64_t i = 0; i < days->correction_count; ++i)
        if (days->corrections[i].session == nullptr
            || !pineforge::valid_session_date(days->corrections[i].yyyymmdd)) return false;
    for (std::uint64_t i = 0; i < days->trading_day_count; ++i) {
        const std::int64_t* day = days->trading_days + 2 * i;
        if (day[0] >= day[1] || (i != 0 && day[-1] > day[0])) return false;
    }
    return true;
}

pineforge::SymInfo symbol_of(const pineforge::SelectedPlanRequest& request,
                             const pf_selected_plan_days_v1& days) {
    pineforge::SymInfo symbol;
    /* "stock;extended": the type, and the kind of session behind it. */
    const std::string text = days.symbol_type;
    const auto kind = std::min(text.find(';'), text.size());
    if (kind != 0) symbol.type = text.substr(0, kind);
    if (kind != text.size()) symbol.session_kind = text.substr(kind + 1);
    symbol.timezone = request.engine_timezone.empty() ? "UTC" : request.engine_timezone;
    symbol.session = request.session.empty() ? "24x7" : request.session;
    if (days.holiday_count != 0)
        symbol.session_holidays.assign(days.holidays, days.holidays + days.holiday_count);
    for (std::uint64_t i = 0; i < days.correction_count; ++i)
        symbol.session_corrections.emplace_back(days.corrections[i].yyyymmdd, days.corrections[i].session);
    pineforge::take_days_off(symbol.session_corrections, symbol.session_holidays);
    return symbol;
}

pineforge::SessionDates trading_days_of(const pf_selected_plan_days_v1& days) {
    pineforge::SessionDates::Values listed;
    listed.reserve(static_cast<std::size_t>(days.trading_day_count));
    for (std::uint64_t i = 0; i < days.trading_day_count; ++i)
        listed.emplace_back(days.trading_days[2 * i], days.trading_days[2 * i + 1]);
    return listed;
}

/* The lists of one call, for the rule that counts trading dates. The planner has
 * put them in force before it asks. */
struct PlannedMarket {
    const pineforge::SymInfo& info;
    const pineforge::SessionDates& days;
    const pineforge::native_calendar::SessionCalendar* calendar;
    std::int64_t last_row;

    int scope() const noexcept { return 0; }
    const pineforge::SymInfo& symbol() const noexcept { return info; }
    const pineforge::SessionDates& trading_days() const noexcept { return days; }
    const pineforge::native_calendar::SessionCalendar* hours() const noexcept { return calendar; }
    std::int64_t last_bar() const noexcept { return last_row; }
    bool note_live(std::int64_t) const noexcept { return false; }
};

/* The planner with the market's days. The bars of a chart of several days that
 * is made from other bars are counted from the rows at hand, as the run does. */
pineforge::SelectedPrimaryPlan plan_with_days(const pineforge::SelectedPlanRequest& request,
                                              const pf_selected_plan_days_v1& listed,
                                              const pineforge::Bar* rows, std::size_t count) {
    namespace nc = pineforge::native_calendar;
    namespace source = pineforge::source;
    using Bars = std::shared_ptr<pineforge::TimeframeAggregator::PeriodSource>;
    pineforge::SymInfo symbol = symbol_of(request, listed);
    const pineforge::SessionDates trading_days = trading_days_of(listed);
    const auto input = nc::parse_timeframe(request.input_tf);
    const auto told = symbol.session_holidays;
    // As the run counts its dates (PineStrategyHost::prepare_native_begin).
    if (input && input->is_fixed() && trading_days.empty())
        pineforge::internal::TradingCalendarScope::drop_traded_evenings(symbol, rows, count);
    pineforge::SelectedPlanDays days{symbol, trading_days, {}};

    const auto chart = nc::parse_timeframe(request.script_tf);
    const auto hours = nc::parse_session(symbol.session, symbol.timezone, nc::as_written);
    if (input && chart && chart->unit() == nc::TimeframeUnit::Day && chart->count() >= 2
        && nc::compatibility(*input, *chart).pairing != nc::TimeframePairing::Passthrough) {
        days.chart_bars = [&](const pineforge::Bar* kept, std::size_t n) -> Bars {
            if (n > static_cast<std::size_t>(std::numeric_limits<int>::max())) return nullptr;
            source::MultiDayFeeds feeds;
            feeds.days = chart->count();
            /* Without rows the scheduled dates count, as in a run before its first bar. */
            if (n == 0) feeds.scheduled_from = request.fed_start_ms;
            feeds.chart = kept;
            feeds.n_chart = static_cast<int>(n);
            feeds.daily_chart = pineforge::internal::tf_to_clock_seconds(request.input_tf) == 86400;
            feeds.from_own_day = true;
            feeds.aux = reinterpret_cast<const pineforge::Bar*>(listed.security_rows);
            feeds.n_aux = static_cast<std::size_t>(listed.security_row_count);
            feeds.tz = symbol.timezone;
            feeds.session = symbol.session;
            feeds.exchange_calendar = n != 0 && trading_days.empty()
                && pineforge::internal::trades_in_listed_sessions(symbol.type)
                && !(hours && nc::fills_the_day(*hours))
                && source::held_dates_count(feeds, told, request.input_tf);
            feeds.begins_on_day_off = source::begin_on_one_of(told, feeds);
            Bars ordinary = source::make_multi_day_period_source(feeds);
            if (!ordinary) return nullptr;
            const PlannedMarket market{symbol, trading_days, hours ? &*hours : nullptr,
                                       n != 0 ? kept[n - 1].timestamp : std::numeric_limits<std::int64_t>::max()};
            return source::multi_day_detail::make_owned<source::CountedDates<PlannedMarket>>(
                market, *chart, std::move(ordinary));
        };
    }
    return pineforge::plan_selected_primary_with_days(rows, count, request, days);
}

/* ── Result ─────────────────────────────────────────────────────── */

/* The C++ enumerators mapped explicitly to the frozen words (0 Ok, 1
 * RequestInvalid, 2 CalendarUnsupported, 3 BoundaryUnaligned, 4
 * FeedRangeInvalid, 5 RowsUnordered, 6 InternalError). The word is not inferred
 * from the enumerator's value or width, and a new enumerator is a compile error
 * here. A value outside the enumeration is a bridge failure. */
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic error "-Wswitch"
#endif
bool status_word_of(pineforge::SelectedPlanStatus status, std::int32_t& word) noexcept {
    switch (status) {
    case pineforge::SelectedPlanStatus::Ok:
        word = 0;
        return true;
    case pineforge::SelectedPlanStatus::RequestInvalid:
        word = 1;
        return true;
    case pineforge::SelectedPlanStatus::CalendarUnsupported:
        word = 2;
        return true;
    case pineforge::SelectedPlanStatus::BoundaryUnaligned:
        word = 3;
        return true;
    case pineforge::SelectedPlanStatus::FeedRangeInvalid:
        word = 4;
        return true;
    case pineforge::SelectedPlanStatus::RowsUnordered:
        word = 5;
        return true;
    case pineforge::SelectedPlanStatus::InternalError:
        word = 6;
        return true;
    }
    return false;
}
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

/* The option is ASCII, NUL-terminated and zero-padded in 32 bytes. One that is
 * longer than 31 characters, or holds a NUL or a non-ASCII byte, is a bridge
 * failure and is never truncated into another error. */
bool copy_option(const std::string& option, char (&target)[kOptionCapacity]) noexcept {
    if (option.size() >= kOptionCapacity) return false;
    for (const char ch : option) {
        const unsigned char byte = static_cast<unsigned char>(ch);
        if (byte == 0u || byte >= 0x80u) return false;
    }
    std::memset(target, 0, kOptionCapacity);
    std::memcpy(target, option.data(), option.size());
    return true;
}

/* An optional timestamp: absent leaves the zeroed slot and its mask bit clear. */
void put_timestamp(const std::optional<std::int64_t>& source, unsigned bit, std::int64_t& slot,
                    std::uint32_t& mask) noexcept {
    if (!source.has_value()) return;
    slot = *source;
    mask |= std::uint32_t{1} << bit;
}

/* Maps a plan into the zeroed local result. Returns false, leaving the caller to
 * report a bridge failure, when the plan breaks a bridge invariant. */
bool fill_result(const pineforge::SelectedPrimaryPlan& plan,
                 pf_selected_plan_result_v1& local) noexcept {
    std::memset(&local, 0, sizeof local);
    std::int32_t status = 0;
    if (!status_word_of(plan.status, status)) return false;
    if (plan.bound < -1 || plan.bound > 2) return false;
    if (!copy_option(plan.option, local.option)) return false;

    local.struct_size = static_cast<std::uint32_t>(sizeof local);
    local.version = kVersion;
    local.status = status;
    local.bound = static_cast<std::int32_t>(plan.bound);
    local.value_ms = plan.value_ms;
    local.previous_boundary_ms = plan.previous_boundary_ms;
    local.next_boundary_ms = plan.next_boundary_ms;
    local.supplied_input_bars = plan.supplied_input_bars;
    local.supplied_script_bars = plan.supplied_script_bars;
    local.available_script_bars = plan.available_script_bars;
    local.used_script_bars = plan.used_script_bars;
    local.trimmed_script_bars = plan.trimmed_script_bars;
    local.trim_index = plan.trim_index;
    local.fed_input_bars = plan.fed_input_bars;
    local.fed_script_bars = plan.fed_script_bars;
    local.preroll_input_bars = plan.preroll_input_bars;
    local.window_input_bars = plan.window_input_bars;
    local.window_script_bars = plan.window_script_bars;
    local.trim_start_ms = plan.trim_start_ms;

    /* Bits 0..7 are the eight optional timestamps in the result's field order. */
    std::uint32_t mask = 0;
    put_timestamp(plan.preroll_first_bar_ms, 0, local.preroll_first_bar_ms, mask);
    put_timestamp(plan.preroll_last_bar_ms, 1, local.preroll_last_bar_ms, mask);
    put_timestamp(plan.supplied_first_data_ms, 2, local.supplied_first_data_ms, mask);
    put_timestamp(plan.supplied_last_data_ms, 3, local.supplied_last_data_ms, mask);
    put_timestamp(plan.fed_first_data_ms, 4, local.fed_first_data_ms, mask);
    put_timestamp(plan.fed_last_data_ms, 5, local.fed_last_data_ms, mask);
    put_timestamp(plan.window_first_data_ms, 6, local.window_first_data_ms, mask);
    put_timestamp(plan.window_last_data_ms, 7, local.window_last_data_ms, mask);
    local.present_mask = mask;

    local.shortfall = plan.shortfall ? 1u : 0u;
    local.complete_pending_preroll_at_horizon =
        plan.complete_pending_preroll_at_horizon ? 1u : 0u;
    local.reserved = 0u;
    return true;
}

/* Both planning exports; `days` is NULL for the one without them. */
int plan_into(const pf_selected_plan_request_v1* request, const pf_selected_plan_days_v1* days,
              const pf_bar_t* rows, std::uint64_t count, pf_selected_plan_result_v1* out) noexcept {
    /* Every refusal of the descriptors, and of the count, is -1 and happens
     * before anything could be written. */
    if (!output_header_valid(out) || !request_valid(request)) return -1;
    std::size_t row_count = 0;
    if (!row_count_of(count, row_count)) return -1;

    try {
        const pineforge::SelectedPlanRequest planner = planner_request_of(*request);
        /* The rows are never dereferenced here: a NULL pointer with a positive
         * count reaches the planner, which refuses it as RequestInvalid. */
        const auto* native = reinterpret_cast<const pineforge::Bar*>(rows);
        const pineforge::SelectedPrimaryPlan plan = days
            ? plan_with_days(planner, *days, native, row_count)
            : pineforge::plan_selected_primary(native, row_count, planner);

        pf_selected_plan_result_v1 local;
        if (!fill_result(plan, local)) return -3;
        *out = local;  /* the one write: a whole result or nothing */
        return 0;
    } catch (const std::bad_alloc&) {
        return -2;
    } catch (...) {
        return -3;
    }
}

}  // namespace

/* ── Exports ────────────────────────────────────────────────────── */

PF_API uint32_t pf_selected_plan_version(void) { return kVersion; }

PF_API int pf_plan_selected_primary_v1(const pf_selected_plan_request_v1* request,
                                       const pf_bar_t* rows, uint64_t count,
                                       pf_selected_plan_result_v1* out) {
    return plan_into(request, nullptr, rows, count, out);
}

PF_API int pf_plan_selected_primary_with_days_v1(const pf_selected_plan_request_v1* request,
                                                 const pf_selected_plan_days_v1* days,
                                                 const pf_bar_t* rows, uint64_t count,
                                                 pf_selected_plan_result_v1* out) {
    if (!days_valid(days)) return -1;
    return plan_into(request, days, rows, count, out);
}
