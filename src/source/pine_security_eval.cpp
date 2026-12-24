#include <pineforge/source/pine_strategy_host.hpp>
/*
 * pine_security_eval.cpp — Pine's request.security evaluator semantics
 *
 * The kernel owns the higher-timeframe feed store and its routing: the
 * evaluator registry, the timeframe aggregator, the native feed store, the
 * dispatch into evaluate_security(). What TradingView does with a completed
 * or in-progress bucket -- barmerge.lookahead / barmerge.gaps publication,
 * ticker.heikinashi substitution, the requested data window, the historical
 * lookahead projection, request.security_lower_tf arrays, the calling
 * chart bar's publication boundary -- is this source host's, composed here
 * around the kernel's primitives.
 */

#include "../canonical_json.hpp"
#include "../engine_internal.hpp"
#include "../native_calendar_memo.hpp"
#include "../native_execution_consumer.hpp"
#include "../native_feed_period.hpp"
#include "../session_grid_policy.hpp"
#include "../timezone.hpp"
#include "pine_host_reads.hpp"
#include "pine_run_failure.hpp"
#include "pine_value_admission.hpp"

#include <pineforge/ta.hpp>
#include <pineforge/timeframe.hpp>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

namespace pineforge {

using namespace internal;

namespace {

template <class Feeds>
int requested_feed_index(const Feeds& feeds, const std::string& tf) {
    const auto requested = internal::native_feed_period(tf);
    for (std::size_t i = 0; i < feeds.size(); ++i) {
        if (internal::native_feed_period(feeds[i].tf) == requested)
            return static_cast<int>(i);
    }
    return -1;
}

// The request door owns literal parse failures. Catch only the numeric
// parser's failures here; registration and other arguments keep their codes.
int request_timeframe_seconds(const std::string& tf, bool lower_tf_array_requested) {
    int requested_seconds = 0;
    try {
        requested_seconds = internal::tf_to_clock_seconds(tf);
    } catch (const std::invalid_argument&) {
        source::refuse_security_timeframe(tf, lower_tf_array_requested ? "security_lower_tf" : "security");
    } catch (const std::out_of_range&) {
        // Refuse the unrepresentable request below.
    }
    // Calendar month has no fixed second count: -1 is its parsed marker.
    if (requested_seconds <= 0 && requested_seconds != -1) {
        const char* api = lower_tf_array_requested
            ? "request.security_lower_tf" : "request.security";
        throw coded<std::runtime_error>(
            RunFailureCode::request_timeframe_invalid, {{"api", api}},
            std::string(api) + ": invalid timeframe literal '" + tf + "'"
        );
    }
    return requested_seconds;
}

// Whether whole rows make up each bar of `timeframe`. A month is made of whole days,
// however many it has.
bool rows_divide(const std::string& rows, const std::string& timeframe) {
    const int row = tf_to_seconds(rows), bar = tf_to_seconds(timeframe);
    if (row <= 0 || bar <= 0) return false;
    return (tf_is_monthly(timeframe) && !tf_is_monthly(rows) ? kSecPerDay : bar) % row == 0;
}

// Where the next trading day opens behind the early close of a date. The run's days have to be in force.
std::int64_t opening_behind(std::int64_t close, const std::string& tz, const std::string& session) {
    using Days = internal::TradingCalendarScope;
    const auto own = Days::corrected_day(close, tz, session);
    const auto day = Days::listed_day(own ? own->date : internal::session_trading_date(close, tz, session),
                                      tz, session);
    return session_covered_instant_ms(day ? day->usual_close : close, tz, session);
}

[[noreturn]] void missing_security_feed(const std::string& symbol, const std::string& tf,
                                       const RunFailureArgs& args = {}) {
    throw coded<std::runtime_error>(
        RunFailureCode::other_symbol_feed_missing, args,
        "request.security: no feed is installed for symbol '" + symbol + "' at timeframe '" + tf + "'");
}

}  // namespace


// --- register_security_eval ---
void source::PineStrategyHost::register_security_chart_eval(
        int sec_id, const std::string& requested_tf, const std::string& input_tf,
        bool lookahead_on, bool gaps_on, bool heikinashi) {
    register_security_eval(sec_id, requested_tf, input_tf, lookahead_on, gaps_on, heikinashi);
}

void source::PineStrategyHost::mark_security_series_selected(int sec_id) {
    if (std::any_of(security_eval_states_.rbegin(), security_eval_states_.rend(),
                    [sec_id](const auto& state) { return state.sec_id == sec_id; })) {
        pine_security_state(sec_id).series_selected_timeframe = true;
        return;
    }
    const auto other = foreign_security_sites_.find(sec_id);
    if (other != foreign_security_sites_.end()) {
        other->second.series_selected_timeframe = true;
        return;
    }
    throw coded<std::runtime_error>(
        RunFailureCode::request_unsupported, {{"reason", "unknown_security_id"}},
        "request.security: unknown evaluator id " + std::to_string(sec_id));
}

void source::PineStrategyHost::limit_security_bars(int sec_id, double count) {
    const double limit = count >= 1 ? count : 0;  // 0 for a missing count, too
    const auto own = pine_security_states_.find(sec_id);
    if (own != pine_security_states_.end()) own->second.bar_limit = limit;
    const auto other = foreign_security_sites_.find(sec_id);
    if (other != foreign_security_sites_.end()) other->second.bar_limit = limit;
}

void source::PineStrategyHost::register_security_eval(
        int sec_id, const std::string& requested_tf, const std::string& input_tf,
        bool lookahead_on, bool gaps_on, bool heikinashi, bool /*historical_lookahead_projection*/) {
    register_security_eval(sec_id, requested_tf, input_tf, lookahead_on, gaps_on, heikinashi);
}

void source::PineStrategyHost::register_security_eval(
        int sec_id, const std::string& requested_tf, const std::string& input_tf,
        bool lookahead_on, bool gaps_on, bool heikinashi) {
    const std::string& evaluator_input_tf =
        security_input_tf_.empty() ? input_tf : security_input_tf_;
    // Match the kernel's parse condition. With no input yet, validation
    // remains deferred; an empty request is registered as it is and names the
    // chart's timeframe (validate_security_timeframes resolves it per run).
    if (!evaluator_input_tf.empty() && !requested_tf.empty()) {
        request_timeframe_seconds(requested_tf, false);
    }
    const std::size_t before = security_eval_states_.size();
    // Generated configure_security_evaluators() opens with
    // security_eval_states_.clear(): the first site registered into an empty
    // registry starts this host's per-site table over with it.
    if (before == 0) pine_security_states_.clear();
    BacktestEngine::register_security_eval(sec_id, requested_tf, input_tf);
    if (security_eval_states_.size() <= before) return;
    PineSecurityEvalState& pine = pine_security_states_[sec_id];
    pine = PineSecurityEvalState{};
    pine.gaps_on = gaps_on;
    pine.lookahead_on = lookahead_on;
    pine.heikinashi = heikinashi;
}


// --- register_security_lower_tf_eval ---
// The run supplies the chart and feed clocks. Registration only identifies
// an array request and pins its merge flags off.
void source::PineStrategyHost::validate_lower_tf_literal(
        const std::string& requested_tf, const std::string& input_tf) const {
    const std::string& evaluator_input_tf =
        security_input_tf_.empty() ? input_tf : security_input_tf_;
    // The lower-TF door must own a malformed literal before delegating to
    // scalar registration, which does not yet know this site's array API.
    if (!evaluator_input_tf.empty() && !requested_tf.empty()) {
        request_timeframe_seconds(requested_tf, true);
    }
}

void source::PineStrategyHost::register_security_lower_tf_eval(
        int sec_id, const std::string& requested_tf, const std::string& input_tf) {
    validate_lower_tf_literal(requested_tf, input_tf);
    auto before = security_eval_states_.size();
    register_security_eval(sec_id, requested_tf, input_tf, false, false);
    if (security_eval_states_.size() > before) {
        pine_security_state(sec_id).lower_tf_array_requested = true;
    }
}

void source::PineStrategyHost::register_security_lower_tf_eval(
        int sec_id, const std::string& symbol, const std::string& requested_tf,
        const std::string& input_tf, bool ignore_invalid_symbol) {
    validate_lower_tf_literal(requested_tf, input_tf);
    register_security_eval(sec_id, symbol, requested_tf, input_tf, false, false,
                           ignore_invalid_symbol);
    foreign_security_sites_.at(sec_id).kind = ForeignSecuritySite::Kind::IntrabarArray;
}


bool source::PineStrategyHost::security_series_slot_is_new(int sec_id) const noexcept {
    for (auto it = request_delivery_stack_.rbegin(); it != request_delivery_stack_.rend(); ++it) {
        if (!it->runtime_cursor && it->sec_id == sec_id)
            return it->slot_write == SlotWrite::Append;
    }
    // Outside a callback there is no write. Preserve the raw aggregate query.
    for (const auto& state : security_eval_states_) {
        if (state.sec_id == sec_id)
            return !pine_security_state(sec_id).lookahead_on || state.current_sub_bar_count <= 1;
    }
    return true;
}

source::PineRequestDelivery source::PineStrategyHost::current_request_delivery(
        int sec_id) const noexcept {
    for (auto it = request_delivery_stack_.rbegin();
         it != request_delivery_stack_.rend(); ++it) {
        if (it->runtime_cursor == nullptr && it->sec_id == sec_id)
            return it->delivery;
    }
    const auto found = pine_security_states_.find(sec_id);
    return found == pine_security_states_.end()
        ? PineRequestDelivery{} : found->second.last_request_delivery;
}

source::PineRequestReadBinding source::PineStrategyHost::current_request_read(int) const noexcept {
    // A registered request takes no bar before the script runs that the script
    // may not read yet (feed_request_row), so it always reads its current value.
    PineRequestReadBinding binding;
    binding.caller = request_active_chart_caller_ != 0
        ? request_active_chart_caller_ : request_active_caller_;
    binding.caller_valid = binding.caller != 0;
    return binding;
}

source::PineRequestDelivery source::PineStrategyHost::current_request_delivery(
        const PineRuntimeSecurityCursor& cursor) const noexcept {
    if (!request_cursor_is_current(cursor)) return {};
    for (auto it = request_delivery_stack_.rbegin();
         it != request_delivery_stack_.rend(); ++it) {
        if (it->runtime_cursor == &cursor) return it->delivery;
    }
    return cursor.last_request_delivery;
}

source::PineRequestReadBinding source::PineStrategyHost::current_request_read(
        const PineRuntimeSecurityCursor& cursor) const noexcept {
    PineRequestReadBinding binding;
    if (!request_cursor_is_current(cursor)) return binding;
    const auto parent = request_runtime_parent(cursor);
    if (parent.caller == 0) return binding;
    const bool selection_allowed = request_runtime_selection_allowed(cursor, parent);
    if (selection_allowed)
        binding.action = PineRequestReadAction::BaseCarry;
    const auto found = request_caller_ids_.find(
        request_runtime_caller_key(cursor.request_instance, parent.caller));
    if (!found) return binding;
    binding.caller = *found;
    binding.caller_valid = true;
    const auto& selected = cursor.selected_request_delivery;
    if (selection_allowed && cursor.selected_request_available
        && selected.caller_valid && selected.eligible && selected.actual_complete
        && selected.requested_slot >= 0
        && selected.caller == binding.caller) {
        binding.action = PineRequestReadAction::Selected;
    }
    return binding;
}

bool source::PineStrategyHost::same_requested_bucket(
        const SecurityEvalState& state, const Bar& bar) {
    // A sparse first child can be stamped later than its bucket's open.
    const auto previous = state.current_bar.timestamp;
    return previous == bar.timestamp
        || state.aggregator.bucket_open_ms(previous) == state.aggregator.bucket_open_ms(bar.timestamp);
}

void source::PineStrategyHost::scope_inner_requests(
        std::optional<RuntimeCallerScope>& scope, const SecurityEvalState& state,
        const PineSecurityEvalState& pine, bool complete) {
    auto& contexts = runtime_contexts();
    if (!contexts.history_enabled()) return;
    // A bar can be given out before its last row has come: with lookahead, where the first
    // row of a chart bar reads all the periods that end in it (read_request_periods), and always
    // one of another symbol, which runs as the chart bar opens.
    const auto whole = [&] {
        if (foreign_context_) return true;
        const auto& periods = request_inputs(state).reads_periods;
        return (periods ? *periods : reads_request_periods(state.tf, pine.lookahead_on))
            || (pine.lookahead_on && (complete || pine.historical_projection_dispatched));
    };
    scope.emplace(contexts, static_cast<std::uint64_t>(state.sec_id) + 1, whole());
}

void source::PineStrategyHost::dispatch_requested_slot(
        SecurityEvalState& state, const PineSecurityEvalState& pine, const Bar& bar, std::int64_t shown_ms) {
    // Compare before replacing the prior bar. A slot is open only if this
    // site already delivered this requested bucket at this history address.
    auto& frame = request_delivery_stack_.back();
    const auto slot = frame.delivery.requested_slot;
    const bool open = slot >= 0 && pine.last_request_delivery.requested_slot == slot
        && same_requested_bucket(state, bar);
    frame.slot_write = open ? SlotWrite::Rewrite : SlotWrite::Append;
    if (foreign_context_ && &state == &foreign_context_->eval) {
        // close[1] still needs the prior close, so only the opening moves on.
        state.current_bar.timestamp = bar.timestamp;
    } else {
        state.current_bar = bar;
    }
    std::optional<RuntimeCallerScope> inner;
    scope_inner_requests(inner, state, pine, frame.delivery.actual_complete);
    Bar shown = bar;
    shown.timestamp = shown_ms;
    dispatch_security_eval(state, shown, frame.delivery.publication, slot);
}

bool source::PineStrategyHost::shows_chart_stamps(const std::string& timeframe) const {
    // Each bar that a request shows asks this. Reading the texts costs the most, so it comes last. Beside
    // rows of a day the official bars have the stamps of these already (stamped_as_rows).
    return (script_tf_seconds_ <= 0 || script_tf_seconds_ >= kSecPerDay) && !foreign_context_
        && std::any_of(native_security_feeds_.begin(), native_security_feeds_.end(),
                       [](const NativeSecurityFeed& feed) { return !feed.opened.empty(); })
        && !internal::tf_is_shorter_than_day(timeframe) && internal::tf_is_shorter_than_day(input_tf_);
}

std::int64_t source::PineStrategyHost::chart_stamp(const std::string& timeframe, std::int64_t open) const {
    if (!shows_chart_stamps(timeframe)) return open;
    const auto chart = NativeExecutionConsumer::bound(*this).script_calendar_interval(open);
    if (!chart || chart->open_ms == open) return open;
    // By the hours a chart bar can open two days behind its first date, a Saturday that trades. The day or the
    // week that opens there lies inside the chart bar then. A month that holds both dates opens with it.
    const auto opened = opening_behind_stamp(*chart);
    if (opened != open && (chart->eligible_open_ms != open
            || internal::timeframe_changes(opened, open, timeframe, syminfo_.timezone, syminfo_.session))) return open;
    return goes_on_behind_file(timeframe, open) ? open : chart->open_ms;
}

bool source::PineStrategyHost::goes_on_behind_file(const std::string& timeframe, std::int64_t open) const {
    const auto unit = calendar_period_for(timeframe);
    // The chart's own weeks and months have the chart's own times, and those of the exchange have theirs.
    if (unit < CalendarPeriod::WEEK || is_chart_timeframe(timeframe)
        || requested_feed_index(native_security_feeds_, timeframe) >= 0) return false;
    const int days = requested_feed_index(native_security_feeds_, "D");
    if (days < 0) return false;
    const auto& file = native_security_feeds_[static_cast<std::size_t>(days)];
    if (file.rows().empty()) return false;
    const bool one_day = file.rows().back().timestamp <= open;  // the file has its first day alone, or none
    if (symbol_calendar_.empty())
        return one_day || (!file.behind.empty()
            && requested_open_ms(timeframe, file.behind.front(), nullptr, false) <= open);
    // Where all trading days are listed, only several months show their opening.
    const auto frame = native_calendar::parse_timeframe(timeframe);
    return one_day && unit == CalendarPeriod::MONTH && frame && frame->count() > 1;
}

bool source::PineStrategyHost::carries_stamps(const std::string& timeframe) const {
    const auto frame = native_calendar::parse_timeframe(timeframe);
    return is_chart_timeframe(timeframe) || !frame || frame->count() == 1
        || calendar_period_for(timeframe) != CalendarPeriod::DAY;
}

std::int64_t source::PineStrategyHost::shown_time(
        const std::string& timeframe, std::int64_t open, std::int64_t stamp) const {
    return stamp == open || carries_stamps(timeframe) ? stamp : open;
}

std::int64_t source::PineStrategyHost::opening_of_stamp(const std::string& timeframe, std::int64_t stamp) const {
    if (!shows_chart_stamps(timeframe)) return stamp;
    const auto chart = NativeExecutionConsumer::bound(*this).script_calendar_interval(stamp);
    return chart && chart->open_ms == stamp ? opening_behind_stamp(*chart) : stamp;
}

using OpeningOf = source::detail::TimeframeChangeState::OpeningOf;

// The opening that `ask` finds by this many rows of the chart, or of another symbol, whose `series` is its feed + 1.
// Each row that a request takes can ask again.
template<class Run, class Ask>
static std::int64_t kept_opening(Run* run, std::int64_t open, std::size_t rows, OpeningOf of, const Ask& ask,
                                 std::size_t series = 0) {
    if (!run) return ask();
    auto& kept = run->read_openings;
    const auto known = std::find_if(kept.begin(), kept.end(), [&](const auto& answer) {
        return answer.open == open && answer.rows == rows && answer.of == of && answer.series == series;
    });
    if (known != kept.end()) return known->shown;
    const std::int64_t shown = ask();
    kept[run->next_read_opening++ % kept.size()] = {open, shown, rows, of, series};
    return shown;
}

std::int64_t source::PineStrategyHost::opening_behind_stamp(const native_calendar::NativeInterval& chart) const {
    const auto stamp = chart.open_ms, by_hours = chart.eligible_open_ms;
    if (by_hours <= stamp) return by_hours;
    const auto rows = calendar_input();
    auto* const run = detail::timeframe_change_state(*this);
    return kept_opening(run, stamp, rows.size(), OpeningOf::chart_bar, [&]() -> std::int64_t {
        const auto* const first = std::lower_bound(rows.begin(), rows.end(), stamp,
            [](const Bar& row, std::int64_t ms) { return row.timestamp < ms; });
        // A live run keeps no rows behind its warmup. Its bars are stamped where they open.
        if (first == rows.end() && !scheduler_.retains_stream()) return by_hours;
        const auto at = first == rows.end() ? stamp : first->timestamp;
        if (at >= by_hours) return by_hours;
        // A row outside all hours, such as a late one of the day before, doesn't open the bar. Neither does
        // trading that counts for the date of that opening, as on a day off.
        using Days = internal::TradingCalendarScope;
        const auto trading_days = scoped_trading_days();
        const NativeDayPartitionScope by_clock(nullptr);  // the same answer wherever it is asked first
        const auto &tz = syminfo_.timezone, &session = syminfo_.session;
        const bool trades = dated_session(symbol_calendar_, at) || session_trades_at(session, tz, at)
            || Days::holds_extra_date(at, tz, session, true);
        if (!trades || !internal::timeframe_changes(at, by_hours, "1D", tz, session)) return by_hours;
        return std::clamp(session_period_open_ms(at, tz, session, CalendarPeriod::DAY), stamp, at);
    });
}

std::int64_t source::PineStrategyHost::calling_open_ms(const internal::RequestedBar& calling) const {
    if (!is_na(calling.end_ms)) return calling.open_ms;  // a bar of another symbol
    const auto open = opening_of_stamp(calling.timeframe, calling.open_ms);
    return foreign_context_ || calendar_period_for(calling.timeframe) == CalendarPeriod::NONE
        ? open : opening_by_rows(open);
}

std::int64_t source::PineStrategyHost::read_stamp(const std::string& timeframe, std::int64_t stamp) const {
    return calendar_period_for(timeframe) == CalendarPeriod::NONE
            || (shows_chart_stamps(timeframe) && carries_stamps(timeframe))
        ? stamp : read_opening(stamp);
}

std::int64_t source::PineStrategyHost::newest_row_ms() const {
    const auto rows = calendar_input();
    const auto newest = rows.empty() ? current_bar_.timestamp : std::max(rows.back().timestamp, current_bar_.timestamp);
    // A request is worked out ahead of the chart bar that opens it.
    const auto* const request = running_request();
    return request ? std::max(newest, request->open_ms) : newest;
}

std::optional<bool> source::PineStrategyHost::mondays_open_on_friday(std::int64_t ms) const {
    // Where the usual hours open the next week: with the night of a Monday, on Friday's evening.
    const auto monday = [&] {
        const NativeDayPartitionScope nominal(nullptr);
        const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
        return session_period_close_ms(ms, syminfo_.timezone, syminfo_.session, CalendarPeriod::WEEK);
    }();
    const auto shown = evening_on_file(monday, std::nullopt, true);
    return shown ? std::optional(*shown == monday) : std::nullopt;
}

std::int64_t source::PineStrategyHost::read_opening(std::int64_t open) const {
    // A script can ask this on every bar, and most hours have no such night.
    const auto& hours = calendar_hours();
    if (!hours || hours->dated() || !native_calendar::splits_overnight(*hours)) return open;
    return kept_opening(detail::timeframe_change_state(*this), open, calendar_input().size(), OpeningOf::period,
                        [&] { return opening_by_rows(open, std::nullopt, true); },
                        foreign_context_ ? foreign_context_->feed + 1 : 0);
}

std::int64_t source::PineStrategyHost::opening_by_rows(
        std::int64_t open, std::optional<std::int64_t> row_ms, bool read_by_script) const {
    return evening_on_file(open, row_ms, read_by_script).value_or(open);
}

std::optional<std::int64_t> source::PineStrategyHost::evening_on_file(
        std::int64_t open, std::optional<std::int64_t> row_ms, bool read_by_script) const {
    // A row of a day or longer shows no evening. Only the stamp of a daily bar can.
    const auto unit = row_unit();
    const bool stamps = read_by_script && unit == CalendarPeriod::DAY;
    if (unit != CalendarPeriod::NONE && !stamps) return open;
    // Each bar can ask this, and most hours have no such night: those of the run tell it at once. The memo
    // goes with the thread's own copy of them, and with another one it would begin anew each time.
    const auto& own_copy = calendar_hours();
    if (!own_copy || own_copy->dated() || !native_calendar::splits_overnight(*own_copy)) return open;
    const auto* const hours = native_calendar::kept_calendar(syminfo_.session, syminfo_.timezone);
    if (!hours) return open;
    // The usual hours tell for which date an evening counts. From Tuesday to Friday it is the one before.
    const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
    auto& memo = native_calendar::window_calendar_memo(*hours);
    if (native_calendar::counts_for_its_date(*hours, open, memo)) return open;
    const auto date = native_calendar::session_day_ordinal(*hours, open, memo);
    const auto any_day = native_calendar::hours_on_any_day(*hours, memo);
    if (!date || date == native_calendar::session_day_ordinal(any_day.calendar, open, any_day.memo)) return open;
    // The list of all trading days can have a day before that date there, such as a Saturday.
    const auto* const dates = trading_dates();
    const auto* const listed = dates ? dated_session(*dates, open) : nullptr;
    if (listed && internal::session_trading_date(listed->second, syminfo_.timezone, syminfo_.session) < *date)
        return open;
    // A date with hours of its own opens with them. So can that day before it, and then it has this evening.
    const auto civil = native_calendar::native_civil_date(*date);
    const auto key = civil.year * 10000 + civil.month * 100 + civil.day;
    const auto& corrections = syminfo_.session_corrections;
    if (std::any_of(corrections.begin(), corrections.end(), [key](const auto& day) { return day.first == key; })) {
        using Days = internal::TradingCalendarScope;
        const Days lists(nullptr, nullptr, &syminfo_);
        const auto held = Days::corrected_day(open, syminfo_.timezone, syminfo_.session);
        if (held && held->date < *date) return open;
        const auto own = Days::corrected_day(open, syminfo_.timezone, syminfo_.session, *date);
        return own && !own->carried ? std::max(open, own->bounds.open) : open;
    }
    const auto rows = calendar_input();
    const auto held = [&](std::int64_t from, std::int64_t until) {
        const auto first = std::lower_bound(rows.begin(), rows.end(), from,
            [](const Bar& row, std::int64_t ms) { return row.timestamp < ms; });
        return first != rows.end() && (stamps ? first->timestamp == from : first->timestamp < until);
    };
    const auto trades = [&](const std::pair<std::int64_t, std::int64_t>& part) {
        const auto from = std::max(part.first, open);
        return (row_ms && from <= *row_ms && *row_ms < part.second) || held(from, part.second);
    };
    const auto day_at = [&](std::int64_t ms) {
        return native_calendar::session_day_at(any_day.calendar, ms, any_day.memo);
    };
    // The first part of the hours that has a row, on any date up to this one. A row outside them shows nothing.
    const auto usual_night = day_at(open);
    auto evening = open;  // right in front of the date
    for (auto day = usual_night; day && day->ordinal <= *date; day = day_at(day->next_origin_ms)) {
        evening = day->origin_ms;
        const auto part = std::find_if(day->spans.begin(), day->spans.end(), trades);
        if (part == day->spans.end()) continue;
        if (day->ordinal < *date) return open;
        if (part == day->spans.begin()) return evening;
        break;  // A row by day leaves open when the night was.
    }
    if (!read_by_script || !usual_night || rows.empty()) return std::nullopt;
    // The market trades the nights of its Mondays on one evening. So the Monday before tells, or the one
    // behind, and so on. Where the data begin later or have ended, as a live run's history has, the nearest
    // ones in them do.
    constexpr std::int64_t hour = 3'600'000, week = 168 * hour;
    const auto nearest = std::max<std::int64_t>(
        std::max(rows.front().timestamp - open, open - rows.back().timestamp) / week, 1);
    for (auto away = nearest; away < nearest + 3; ++away) {
        for (const auto weeks : {-away, away}) {
            // Three hours into the night, so that a clock change in between doesn't leave it.
            auto day = day_at(open + weeks * week + 3 * hour);
            const auto last = day ? day->ordinal + (*date - usual_night->ordinal) : 0;
            const auto by_night = [&] {
                return day && !day->spans.empty() && held(day->spans.front().first, day->spans.front().second);
            };
            if (by_night()) return open;
            while (day && day->ordinal < last) day = day_at(day->next_origin_ms);
            if (by_night()) return evening;
        }
    }
    return std::nullopt;
}

void source::PineStrategyHost::dispatch_pine_request(
        SecurityEvalState& state, const Bar& made, bool publication,
        std::int64_t requested_slot, bool actual_complete) {
    Bar bar = made;
    bar.timestamp = shown_opening(state.aggregator.calendar_period(), made.timestamp);
    PineSecurityEvalState foreign_sidecar;
    auto found = pine_security_states_.find(state.sec_id);
    PineSecurityEvalState& pine = found == pine_security_states_.end()
        ? foreign_sidecar : found->second;
    if (bar.timestamp < pine.first_bar_ms) {
        state.eval_complete_count = 0;  // the first bar it reads is bar 0
        return;
    }
    if (behind_last_bars(bar.timestamp, pine.first_bar_ms)) return clear_gapped_request(state, pine);
    PineRequestDelivery delivery;
    delivery.publication = publication;
    delivery.publication_present = true;
    delivery.actual_complete = actual_complete;
    delivery.requested_slot = requested_slot;
    delivery.caller = request_active_caller_;
    delivery.caller_valid = delivery.caller != 0;
    // The chart's day partition while a site of the chart's own symbol runs
    // (RequestedDayPartitionScope, pine_host_reads.hpp).
    const detail::RequestedDayPartitionScope chart_day(
        NativeExecutionConsumer::bound(*this).pump_ambient(), chart_day_partition_,
        foreign_context_ == nullptr);
    {
        PineRequestDeliveryScope delivery_scope(*this, state.sec_id, delivery, bar.timestamp);
        dispatch_requested_slot(state, pine, bar,
                                read_stamp(state.tf, shown_time(state.tf, bar.timestamp,
                                                                chart_stamp(state.tf, bar.timestamp))));
    }
    pine.last_request_delivery = delivery;
    // An earlier chart bar took this requested bar first (scheduler_release_held_requests).
    if (requested_slot <= pine.slot_before_chart) clear_security(state.sec_id);
}

#ifndef NDEBUG
thread_local std::uint64_t source::detail::lower_tf_index_lookups_for_test = 0;
thread_local bool source::detail::force_lower_tf_index_lookup_for_test = false;
#endif

int source::PineStrategyHost::security_lower_tf_sub_bar_index(int sec_id) const {
    if (foreign_context_ && foreign_context_->eval.sec_id == sec_id)
        return foreign_context_->kind == ForeignSecuritySite::Kind::IntrabarArray
            ? foreign_context_->eval.current_sub_bar_count - 1 : 0;
    for (const auto& state : security_eval_states_) {
        if (state.sec_id == sec_id) {
            if (!request_delivery_stack_.empty()) {
                const auto& frame = request_delivery_stack_.back();
                if (frame.sec_id == sec_id && frame.synthesized_index)
                    return *frame.synthesized_index;
            }
#ifndef NDEBUG
            ++detail::lower_tf_index_lookups_for_test;
#endif
            return pine_security_state(sec_id).lower_tf_sub_bar_index;
        }
    }
    return 0;
}


void source::PineStrategyHost::prune_pine_security_states() {
    for (auto it = pine_security_states_.begin(); it != pine_security_states_.end();) {
        bool registered = false;
        for (const auto& state : security_eval_states_) {
            if (state.sec_id == it->first) {
                registered = true;
                break;
            }
        }
        it = registered ? std::next(it) : pine_security_states_.erase(it);
    }
}


// Registration diagnoses invalid literals. Range and routing decisions
// use zero for an unknown width and keep the clock's monthly marker.
int source::PineStrategyHost::request_clock_seconds(const std::string& tf) noexcept {
    try {
        return internal::tf_to_clock_seconds(tf);
    } catch (...) {
        return 0;
    }
}

void source::PineStrategyHost::check_chart_bound(const std::string& tf) const {
    if (script_tf_.empty()) {
        throw coded<std::runtime_error>(
            RunFailureCode::request_timeframe_unsupported,
            {{"reason", "lower_tf_script_unknown"}},
            "request.security_lower_tf: script timeframe is unknown — cannot validate '"
            + tf + "' against script TF"
        );
    }
    // A shorter unit can last longer than the chart bar, as 14 days do on a chart of weeks.
    // The rows of a chart bar are counted, and those do not give such a one. Inside another
    // request the bars that end in the outer one count, also those that last longer.
    const auto& asks = calling_timeframe();
    const bool enclosed = &asks != &script_tf_, larger = larger_timeframe(tf, asks);
    if (!larger && (enclosed || !finer_timeframe(asks, tf))) return;
    throw coded<std::runtime_error>(
        RunFailureCode::request_timeframe_unsupported,
        {{"reason", "lower_tf_not_finer_than_script"}, {"script_tf", script_tf_}},
        enclosed ? "request.security_lower_tf: requested timeframe '" + tf + "' must not be larger than '" + asks
                + "', the timeframe of the request around it. The unit decides before the number."
            : "request.security_lower_tf: requested timeframe '" + tf
                + "' must be finer than script timeframe '" + script_tf_
                + "'. The timeframe must not be longer than the chart's."
    );
}

void source::PineStrategyHost::validate_security_timeframes(const std::string& input_tf) {
    if (input_tf.empty()) {
        if (!security_eval_states_.empty() || !foreign_security_sites_.empty()) {
            throw coded<std::runtime_error>(
                RunFailureCode::run_options_rejected, {{"option", "input_timeframe"}},
                "request.security cannot infer input timeframe from available input bars; pass input_tf explicitly"
            );
        }
        return;
    }

    // Note: script_tf >= input_tf is enforced separately in
    // BacktestEngine::run() (see engine_run.cpp ~line 199), which throws
    // "script timeframe must be coarser than or equal to input timeframe"
    // when the script_tf/input_tf ratio is invalid. We do not re-check
    // that invariant here.
    int input_seconds = internal::tf_to_clock_seconds(input_tf);
    int script_seconds = script_tf_seconds_;
    // The evaluator takes either the auxiliary rows or the run's input.
    // An empty request must also name the chart when a day holds minute
    // bars of the same nominal length.
    const bool intrabar_bars_supplied = !is_chart_timeframe(input_tf);
    for (auto& state : security_eval_states_) {
        PineSecurityEvalState& pine = pine_security_state(state.sec_id);
        pine.lower_tf_requested = false;
        pine.lower_tf_ratio = 0;
        pine.lower_tf_seconds = 0;
        pine.lower_tf_use_input = false;
        pine.lower_tf_input_aggregation_ratio = 1;
        pine.lower_tf_input_buffer.clear();
        pine.calling_close_completes_partial = false;
        pine.no_loaded_bars = false;
        pine.finer_feed_served = false;
        pine.calling_open_latches_first = false;
        pine.first_bucket_published = false;
        pine.deferred_aux.clear();
        // An empty request.security timeframe names the chart's timeframe:
        // the requested series is the chart's, one requested bar per chart
        // bar. Fed the chart's own bars, a passthrough of the input is that
        // series and stays. Fed finer bars, the site is served as the same
        // request written with this run's chart timeframe, by every rule
        // below and after. That holds for one run: the next validation first
        // gives the site its empty registration back, so a host that registers
        // once and runs again reads the new run's chart.
        if (pine.chart_tf_resolved) state.tf.clear();
        pine.chart_tf_resolved = false;
        if (state.tf.empty() && (intrabar_bars_supplied || pine.lower_tf_array_requested)) {
            state.tf = script_tf_;
            pine.chart_tf_resolved = true;
        }
        if (state.tf.empty()) continue;
        const int requested_seconds =
            request_timeframe_seconds(state.tf, pine.lower_tf_array_requested);
        require_security_timeframe(state.tf, pine.lower_tf_array_requested ? "security_lower_tf" : "security");
        const bool is_calendar_month = requested_seconds == -1;
        // A larger unit than the chart's can have fewer seconds than the input, so this comes
        // before the input is asked for.
        if (pine.lower_tf_array_requested) check_chart_bound(state.tf);

        // At or below the chart cadence the requested rows are already
        // complete. Coarser requests use the native feed on their own
        // completion clock.
        if (!pine.lower_tf_array_requested && native_security_feed_enabled()
            && (finer_timeframe(state.tf, script_tf_) || (script_seconds == -1 && !is_calendar_month)
                || internal::native_feed_period(state.tf) == internal::native_feed_period(script_tf_))
            && requested_feed_index(native_security_feeds_, state.tf) >= 0) {
            pine.lower_tf_use_input = true;
            continue;
        }
        // TradingView has one series for the chart and for a request of its symbol and
        // timeframe. Without official bars the request takes the chart's (takes_chart_bar).
        // A live run also shows the bar that still forms, but an array holds whole bars alone.
        if (is_chart_timeframe(state.tf)
            && (pine.lower_tf_array_requested || (intrabar_bars_supplied && !scheduler_.retains_stream()))) {
            pine.lower_tf_requested = pine.lower_tf_array_requested;
            pine.lower_tf_use_input = true;
            pine.lower_tf_ratio = 1;
            continue;
        }

        // A site that the second auxiliary feed serves
        // (pine_aux_finer_security.cpp) is not held to the run's input below.
        bool finer_feed_serves = false;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
        finer_feed_serves = !is_calendar_month && requested_seconds < input_seconds
            && intrabar_bars_supplied
            && route_site_to_aux_security_finer_feed(pine, requested_seconds);
#endif
        if (finer_timeframe(state.tf, input_tf) && !finer_feed_serves) {
            // Nobody handed in bars as fine as the requested ones, whichever
            // way the bars came in: a value is na and an array is empty on
            // every chart bar (see no_loaded_bars).
            pine.no_loaded_bars = true;
            // The chart bar publishes the array, here without an element.
            pine.lower_tf_requested = pine.lower_tf_use_input = pine.lower_tf_array_requested;
            continue;
        }

        if (pine.lower_tf_array_requested) {
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
            const auto& source_tf = security_site_input_tf(state.sec_id, input_tf);
#else
            const auto& source_tf = input_tf;
#endif
            if (!rows_divide(source_tf, state.tf)) {
                throw coded<std::runtime_error>(
                    RunFailureCode::request_timeframe_unsupported,
                    {{"reason", "lower_tf_not_multiple_of_input"}, {"input_tf", input_tf}},
                    "request.security_lower_tf: requested timeframe '" + state.tf
                    + "' is not an integer multiple of input '" + input_tf
                    + "' (cannot aggregate raw input bars to requested TF)"
                );
            }
            pine.lower_tf_requested = true;
            pine.lower_tf_use_input = true;
            // A month counts with its usual length here. The calendar groups its rows.
            pine.lower_tf_seconds = tf_to_seconds(state.tf);
            pine.lower_tf_input_aggregation_ratio = pine.lower_tf_seconds / tf_to_seconds(source_tf);
            pine.lower_tf_ratio = script_seconds / pine.lower_tf_seconds;
        } else if (finer_timeframe(state.tf, script_tf_)
                   || (scheduler_.retains_stream() && (pine.lookahead_on ? opens_inside_chart_bars(state.tf)
                                                                         : straddles_chart_bars(state.tf)))) {
            // Of the finer bars that close in a chart bar the script reads the
            // FIRST one with lookahead and the LAST one without it. TradingView
            // doesn't know how the bars came in, so this holds for one feed of
            // finer bars, for a second feed beside the chart's bars and for a
            // live run. In a live run a longer bar that can end inside a chart bar
            // is taken the same way; over history it is read whole
            // (reads_request_periods). Every
            // completed bar enters the requested history. Two recorded
            // scripts on a 15m chart need just that: with lookahead,
            // request.security(sym, "5", ta.rsi(close, 7)[1]) reads the last
            // 5m bar of the chart bar before. Without it,
            // request.security(sym, "5", ta.highest(high, 20)[1]) fell from
            // 100.0% to 93.7% of its trades when its history advanced only
            // once per chart bar.
            if (pine.lookahead_on) pine.calling_open_latches_first = true;
            else pine.calling_close_completes_partial = true;
        }
    }
    for (const auto& entry : foreign_security_sites_) {
        const auto& site = entry.second;
        const bool lower_array = site.kind == ForeignSecuritySite::Kind::IntrabarArray;
        require_security_timeframe(site.requested_tf, lower_array ? "security_lower_tf" : "security");
        if (!lower_array) continue;
        const auto& tf = site.requested_tf.empty() ? script_tf_ : site.requested_tf;
        request_timeframe_seconds(tf, true);
        check_chart_bound(tf);
    }
}


// A month has no fixed length. Its usual one tells which of two timeframes is shorter.
// One that is too long to count in seconds has -1 and is longer than any other.
bool source::PineStrategyHost::finer_timeframe(const std::string& timeframe, const std::string& than) {
    const int seconds = tf_to_seconds(timeframe), other = tf_to_seconds(than);
    return seconds > 0 && (seconds < other || other < 0);
}

bool source::PineStrategyHost::larger_timeframe(const std::string& timeframe, const std::string& than) {
    const auto one = internal::native_feed_period(timeframe), other = internal::native_feed_period(than);
    return one && other && *one > *other;
}

bool source::PineStrategyHost::longer_timeframe(const std::string& timeframe, const std::string& chart) {
    return finer_timeframe(chart, timeframe) || internal::joined_by_calendar(timeframe, chart);
}

std::optional<std::int64_t> source::PineStrategyHost::end_by_usual_opening(
        std::int64_t ms, std::int64_t close) const {
    // Where neither is in force, `close` goes by the usual opening itself, as beside another symbol's bars.
    const auto* const listed = internal::TradingCalendarScope::days_in_force();
    const auto* const on_file = active_native_day_partition();
    const bool by_list = listed && !listed->empty(), by_file = on_file && !on_file->late_opens.empty();
    if ((!by_list && !by_file) || foreign_context_ || script_tf_seconds_ <= 0
        || script_tf_seconds_ >= kSecPerDay || !native_aggregates_input_bars()) return std::nullopt;
    const auto& run = NativeExecutionConsumer::bound(*this);
    const auto bar = run.script_inputs(ms);
    if (!bar || close == bar->next_period_open_ms) return std::nullopt;
    const auto* const day = by_list ? dated_session(*listed, ms) : nullptr;
    const auto usual = internal::TradingCalendarScope::usual_day(ms, syminfo_.timezone, syminfo_.session);
    std::optional<std::int64_t> opening;
    if (day) {
        opening = day->first;
    } else if (usual && by_file) {
        const auto& late = on_file->late_opens;
        const auto* const found = std::lower_bound(late.begin(), late.end(), usual->from);
        if (found != late.end() && *found < usual->close) opening = *found;
    }
    const auto first = opening ? run.script_calendar_interval(*opening) : std::nullopt;
    if (!first || first->open_ms == *opening) return std::nullopt;
    if (day && bar->open_ms < day->second && day->second <= bar->next_period_open_ms) return day->second;
    // It ends with the hours in front of a break and at their close, unless the list trades on behind that.
    const auto traded = bar->last_traded_close_ms;
    const bool goes_on = traded <= bar->open_ms || (day && usual && traded == usual->close);
    return goes_on ? bar->next_period_open_ms : traded;
}

std::optional<AggregatedBar> source::PineStrategyHost::feed_by_usual_opening(
        TimeframeAggregator& aggregator, const Bar& row, const std::string& timeframe, std::int64_t until) const {
    if (!scheduler_.retains_stream() || foreign_context_ || symbol_calendar_.empty() || calling_request()
        || !is_chart_timeframe(timeframe)) return std::nullopt;
    const auto end = end_by_usual_opening(row.timestamp, na<std::int64_t>());
    const auto chart = end ? NativeExecutionConsumer::bound(*this).script_inputs(row.timestamp) : std::nullopt;
    return chart ? std::optional(aggregator.feed(row, SessionPeriod{chart->open_ms, *end}, until)) : std::nullopt;
}

std::optional<std::int64_t> source::PineStrategyHost::chart_bar_end(std::int64_t chart_open) const {
    const auto close = chart_bar_close_ms(chart_open);
    const auto& run = NativeExecutionConsumer::bound(*this);
    if (!is_na(close) && close > joined_opening(chart_open)) {
        if (const auto end = end_by_usual_opening(chart_open, close)) return end;
        // The exchange can stamp a day at midnight, while the evening before it still trades. The bar of a date
        // with that evening alone carries the stamp, too, and doesn't end with the next day.
        const auto own = !foreign_context_ && detail::quiet_reads(*this).calendar_open_for(chart_open) < chart_open
            ? run.script_calendar_interval(chart_open) : std::nullopt;
        return own && own->next_period_open_ms < close ? own->last_traded_close_ms : close;
    }
    // The hours hold no bar for a stamp in a break or outside them, where a chart bar can open. And on a
    // date that the exchange's daily bars leave out, the day before has ended already. Behind a date that
    // they alone have, a chart bar carries the stamp of that date, but it doesn't end there.
    const auto bar = run.script_calendar_interval(chart_open);
    if (!bar) return std::nullopt;
    const auto open = native_aggregates_input_bars() ? bar->open_ms : chart_open;
    auto end = end_of_bar(open, bar->last_traded_close_ms, script_tf_);
    // A date that the hours leave out, such as a Saturday that trades in the evening alone, has no close in
    // them. A chart bar that the run joins from its rows holds all of these.
    if (end <= open && native_aggregates_input_bars()) return bar->next_period_open_ms;
    // The next chart bar can open before that, behind a break in the hours. On a date that they
    // don't name only the chart's grid tells it. A bar beside the grid keeps its full length.
    while (open == bar->open_ms && end > open) {
        const auto behind = run.script_calendar_interval(end - 1);
        if (!behind || behind->open_ms <= open || behind->open_ms >= end) break;
        end = behind->open_ms;
    }
    return end;
}

std::int64_t source::PineStrategyHost::end_of_bar(
        std::int64_t open, std::int64_t close, const std::string& timeframe) const {
    if (close > open) return close;
    const auto length = std::int64_t{1000} * internal::tf_to_clock_seconds(timeframe);
    if (length <= 0 || length >= 1000 * kSecPerDay
        || open > std::numeric_limits<std::int64_t>::max() - length) return close;
    const auto* hours = native_calendar::kept_calendar(syminfo_.session, syminfo_.timezone);
    const auto frame = native_calendar::parse_timeframe(timeframe);
    const auto cell = hours && frame
        ? native_calendar::interval_containing(*hours, *frame, open) : std::nullopt;
    const auto end = cell && cell->next_input_open_ms > open
        ? std::min(open + length, cell->next_input_open_ms) : open + length;
    // Hours with a night apart from the day that name their days put the night of a Monday on Friday's evening. A
    // market that trades it on Sunday's closes it at the same time of the day, and so any part of a date that the
    // hours leave out.
    if (!hours || hours->dated()
        || !session_grid_policy::night_leg_first(syminfo_.session, syminfo_.timezone, open)) return end;
    const auto any_day = native_calendar::hours_on_any_day(*hours, native_calendar::window_calendar_memo(*hours));
    const auto day = native_calendar::session_day_at(any_day.calendar, open, any_day.memo);
    if (day)
        for (const auto& part : day->spans)
            if (part.first <= open && open < part.second) return std::min(end, part.second);
    return end;
}

std::int64_t source::PineStrategyHost::calling_bar_end() const {
    const auto* calling = calling_request();
    if (!calling) return chart_bar_end(current_bar_.timestamp).value_or(na<std::int64_t>());
    if (!is_na(calling->end_ms)) return calling->end_ms;
    const auto open = calling_open_ms(*calling);
    const auto close = calling->timeframe.empty() ? chart_bar_close_ms(current_bar_.timestamp)
                                                  : own_close(open, calling->timeframe);
    const auto& timeframe = calling_timeframe();
    const auto end = end_of_bar(open, close, timeframe);
    return calendar_period_for(timeframe) == CalendarPeriod::DAY ? regular_days_end(open, end) : weeks_end(open, end);
}

std::int64_t source::PineStrategyHost::chart_inputs_end(std::int64_t end) const {
    if (is_na(end) || foreign_context_) return end;
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    // Without days of its own a run has its usual hours alone, and only an E lets them go on.
    if (syminfo_.session_corrections.empty() && symbol_calendar_.empty())
        return session.find('E') == session.npos ? end : last_moment(end, tz, session);
    const auto trading_days = scoped_trading_days();
    if (!trading_days.passed_close(end, tz, session)) return last_moment(end, tz, session);
    const auto chart = NativeExecutionConsumer::bound(*this).script_calendar_interval(end);
    if (!chart || chart->open_ms >= end) return end;
    if (row_unit() == CalendarPeriod::NONE) return chart->next_period_open_ms;
    // The next row of a day or longer can be stamped ahead of its opening, at the usual close.
    const auto rows = calendar_input();
    const auto* const next = std::lower_bound(rows.begin(), rows.end(), end,
        [](const Bar& row, std::int64_t ms) { return row.timestamp < ms; });
    return next == rows.end() ? chart->next_period_open_ms : std::min(next->timestamp, chart->next_period_open_ms);
}

std::int64_t source::PineStrategyHost::calling_inputs_end(const std::string* rows) const {
    const auto* calling = calling_request();
    // A bar of another symbol takes the chart's rows up to its own close.
    if (calling && !is_na(calling->end_ms)) return calling->end_ms;
    // Over history the rows tell it. Where they can't, as in a live run, the hours and the lists do. The
    // exchange's own bar isn't made of the rows: it ends with the dates that it covers, or ahead of that with
    // the last row before its next one.
    const auto behind = rows ? row_behind_calling_bar(*rows) : std::nullopt;
    const bool by_rows = behind && !official_bars(calling_timeframe());
    const auto end = by_rows ? *behind : calling_bar_end(), until = by_rows ? *behind : chart_inputs_end(end);
    if (!calling) return until;
    auto rows_end = until;
    if (const auto& timeframe = calling_timeframe(); until != end) {
        // Behind an early close it has the rows that late_request_bar gives a bar of its length.
        if (calendar_period_for(timeframe) == CalendarPeriod::NONE) {
            // A bar that is shorter than the chart's has its own cell.
            const std::int64_t seconds = internal::tf_to_clock_seconds(timeframe);
            if (seconds > 0) rows_end = std::min(until, calling->open_ms + 1000 * seconds);
            const auto* const asks = request_delivery_stack_.empty() ? nullptr : &request_delivery_stack_.back();
            const bool ahead = asks && (asks->runtime_cursor ? asks->runtime_cursor->lookahead_on
                                                             : pine_security_state(asks->sec_id).lookahead_on);
            const auto late = late_request_bar(timeframe, seconds, end, ahead);
            // A bar of whole hours can have none of them (LateRequestBar::own).
            if (late) rows_end = std::min(rows_end, late->own ? end : late->rows_end);
            rows_end = std::max(rows_end, end);
        } else if (!made_of_chart_days()
                   && (passed_early_close(end) || late_request_row(calling->aggregator, timeframe, end))) {
            rows_end = end;
        } else if (finer_timeframe(timeframe, script_tf_) || calling_looks_ahead()) {
            // The chart bar goes on with other days, also behind the last one of a week. Without lookahead a
            // longer bar is given out at the end of the chart bar, and those have come by then.
            const auto trading_days = scoped_trading_days();
            rows_end = std::max(end, std::min(until, opening_behind(end, syminfo_.timezone, syminfo_.session)));
        }
    }
    if (!by_rows) rows_end = before_late_dates(rows_end);
    if (behind) rows_end = std::min(rows_end, *behind);
    // A bar can be given out ahead of the end that the hours name, as several days are whose last
    // date is off. Without lookahead it has no more rows then than its chart bar, and neither has a
    // bar inside of it. With lookahead that holds for a bar shorter than the chart's, which can go on
    // behind the chart bar as well, and over history for one in the chart's own timeframe. One of
    // another symbol runs as the chart bar opens and has all rows.
    const bool history = rows && !scheduler_.retains_stream();
    auto chart_open = std::numeric_limits<std::int64_t>::min();
    for (auto bar = request_delivery_stack_.rbegin(); bar != request_delivery_stack_.rend(); ++bar) {
        const auto* const made = bar->runtime_cursor;
        if (made ? made->other_ != nullptr
                 : foreign_security_sites_.find(bar->sec_id) != foreign_security_sites_.end()) return rows_end;
        if (made) {
            const bool own = history && made->chart_timeframe == script_tf_ && is_chart_timeframe(made->timeframe);
            if (made->lookahead_on && !made->finer_.value_or(false) && !own) return rows_end;
            chart_open = made->chart_open;
            continue;
        }
        const auto& registered = pine_security_state(bar->sec_id);
        const bool own = history && std::any_of(security_eval_states_.begin(), security_eval_states_.end(),
            [&](const SecurityEvalState& state) {
                return state.sec_id == bar->sec_id && is_chart_timeframe(state.tf);
            });
        if (registered.lookahead_on && !registered.calling_open_latches_first && !own) return rows_end;
        // One that takes the chart bar itself reads it ahead of that bar's first row.
        const auto* const taken = scheduler_.current_script_bar();
        chart_open = taken ? std::max(registered.chart_row_ms, taken->timestamp) : registered.chart_row_ms;
    }
    if (chart_open == std::numeric_limits<std::int64_t>::min()) return rows_end;  // ahead of the first row
    const auto& run = NativeExecutionConsumer::bound(*this);
    const auto chart = run.script_inputs(chart_open);
    if (!chart) return rows_end;
    rows_end = std::min(rows_end, chart->next_period_open_ms);
    if (!history) return rows_end;
    // The next chart bar can open ahead of that, and then its first row tells it.
    const auto held = known_request_rows(*rows);
    const auto from = [&](std::int64_t at) {
        return std::lower_bound(held.begin(), held.end(), at,
            [](const Bar& row, std::int64_t ms) { return row.timestamp < ms; });
    };
    const auto in_chart_bar = [&](const Bar& row) {
        const auto its = run.script_inputs(row.timestamp);
        return its && its->open_ms == chart->open_ms;
    };
    const auto *const first = from(chart_open), *const last = from(rows_end);
    if (first >= last || !in_chart_bar(*first)) return rows_end;
    const auto* const next = std::partition_point(first, last, in_chart_bar);
    return next == last ? rows_end : next->timestamp;
}

std::optional<std::int64_t> source::PineStrategyHost::chart_bar_known_until(
        std::int64_t chart_open) const {
    const auto close = chart_bar_end(chart_open);
    if (!close) return std::nullopt;
    // A second feed stands beside the chart's own bars, and those are whole. A later row
    // shows that a chart bar is over. A live run ends one by the clock or by the next
    // trade, behind its own last trade.
    const auto held = scheduler_.retained_input();
    const auto* point = scheduler_.retains_stream() ? detail::live_callback_point(*this) : nullptr;
    if (scheduler_uses_aux_security_feed() || (!held.empty() && held.back().timestamp >= *close)
        || (point && point->decision.coordinate.completion != NativeCompletionKind::PartialFinalized))
        return close;
    // In a lazy seal the accepted frontier belongs to a later input.
    // Its close must never replace this observable chart's own close.
    const auto accepted = NativeExecutionConsumer::bound(*this).accepted_completion_interval();
    if (!accepted) return std::nullopt;
    return std::min(*close, end_of_bar(accepted->open_ms,
        std::min(accepted->last_traded_close_ms, accepted->next_period_open_ms), input_tf_));
}

bool source::PineStrategyHost::goes_on_from(std::int64_t ms) const {
    const auto trading_days = scoped_trading_days();
    const auto late = [&](std::int64_t at) {
        return trading_days.behind_early_close(at, syminfo_.timezone, syminfo_.session, true);
    };
    const auto rows = scheduler_.retained_input();
    const auto* row = std::lower_bound(rows.begin(), rows.end(), ms,
        [](const Bar& bar, std::int64_t at) { return bar.timestamp < at; });
    if (row != rows.end() && late(row->timestamp)) return true;
    // A chart bar that was handed in and has no input is a bar, too.
    const auto alone = NativeExecutionConsumer::bound(*this).chart_only_after(ms - 1);
    if (alone && late(*alone)) return true;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    if (aux_security_feed_enabled()) {
        const auto finer = aux_security_bars_.lower_bound_time(ms);
        return finer < aux_security_bars_.size() && late(aux_security_bars_.timestamp(finer));
    }
#endif
    return false;
}

bool source::PineStrategyHost::has_late_rows(bool by_hours) const {
    using Known = ChartClock::LateRows;
    auto& known = chart_clock_.late_rows;
    if (foreign_context_ || known == Known::none) return false;
    // Most runs have no such date.
    if (syminfo_.session_corrections.empty() && symbol_calendar_.empty()) {
        if (!scheduler_.retained_input().empty()) known = Known::none;
        return false;
    }
    // Under the word "extended" every row counts by the hours of the chart. A row of a day or longer has all the
    // trading of its dates, also where it is stamped at an early close.
    if ((!by_hours && syminfo_.session_kind == "extended")
        || (tf_is_daily_or_higher(input_tf_) && !scheduler_uses_aux_security_feed())) return false;
    if (scheduler_.retains_stream()) known = Known::some;  // one can still come
    if (known == Known::some) return true;
    const auto trading_days = scoped_trading_days();
    const auto& dates = syminfo_.session_corrections;
    const bool some = std::any_of(symbol_calendar_.begin(), symbol_calendar_.end(),
            [&](const auto& day) { return goes_on_from(day.second); })
        || std::any_of(dates.begin(), dates.end(), [&](const auto& entry) {
            const auto day = trading_days.listed_day(native_calendar::native_civil_days(
                entry.first / 10000, entry.first / 100 % 100, entry.first % 100),
                syminfo_.timezone, syminfo_.session);
            return day && day->bounds.close < day->usual_close && goes_on_from(day->bounds.close);
        });
    if (!scheduler_.retained_input().empty()) known = some ? Known::some : Known::none;
    return some;
}

bool source::PineStrategyHost::ahead_of_early_close(std::int64_t row_ms) const noexcept {
    using Known = ChartClock::LateRows;
    return chart_clock_.late_rows == Known::none
        || (chart_clock_.late_rows == Known::some && chart_clock_.no_early_close.holds(row_ms));
}

std::optional<std::int64_t> source::PineStrategyHost::passed_early_close(std::int64_t row_ms, bool by_hours) const {
    if (ahead_of_early_close(row_ms) || !has_late_rows(by_hours)) return std::nullopt;
    const auto trading_days = scoped_trading_days();
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    const auto close = trading_days.passed_close(row_ms, tz, session);
    if (close) return trading_days.behind_early_close(row_ms, tz, session, by_hours) ? close : std::nullopt;
    // Nothing on a listed day has passed one, and nothing far from the dates with hours of their own. So it is for
    // the rows around this one, too: these dates stay the same for the whole run, also in a live one.
    const auto* const day = symbol_calendar_day(row_ms);
    if (!day && !symbol_calendar_.empty()) return std::nullopt;
    auto quiet = trading_days.quiet_around(row_ms, tz, session);
    if (!quiet.holds(row_ms)) return std::nullopt;
    if (day) quiet = {std::max(quiet.from, day->first), std::min(quiet.until, day->second)};
    chart_clock_.no_early_close = quiet;
    return std::nullopt;
}

bool source::PineStrategyHost::made_of_chart_days(const std::string* requested) const {
    if (script_tf_seconds_ > 0 && script_tf_seconds_ < kSecPerDay) return false;
    const auto* its = &calling_timeframe();
    if (requested && finer_timeframe(*requested, *its)) return false;
    for (auto bar = request_delivery_stack_.rbegin(); bar != request_delivery_stack_.rend(); ++bar) {
        const auto* const asks = bar->runtime_cursor ? &bar->runtime_cursor->chart_timeframe : &script_tf_;
        if (finer_timeframe(*its, *asks)) return false;
        its = asks;
    }
    return true;
}

std::optional<source::LateRequestBar> source::PineStrategyHost::late_request_bar(
        const std::string& timeframe, std::int64_t seconds, std::int64_t row_ms, bool ahead) const {
    if (seconds <= 0 || seconds >= kSecPerDay || ahead_of_early_close(row_ms)
        || (seconds == script_tf_seconds_ && is_chart_timeframe(calling_timeframe()))) return std::nullopt;
    constexpr std::int64_t quarter = 900, hour = 3600;
    const bool whole_hours = seconds % hour == 0;
    const auto close = passed_early_close(row_ms, whole_hours);
    if (!close) return std::nullopt;
    LateRequestBar bar{*close, *close, *close};
    if (seconds > quarter && !whole_hours) return bar;
    // Whole hours were recorded on regular hours in one piece within one date. On any other ones the close ends
    // such a bar without lookahead, too. No bar has the rows in the rest of its hours, and later ones have theirs.
    const auto* const hours = whole_hours && !ahead
        ? native_calendar::kept_calendar(syminfo_.session, syminfo_.timezone) : nullptr;
    if (hours && (syminfo_.session_kind == "extended" || hours->windows().size() > 1
                  || !native_calendar::within_one_date(*hours))) {
        const auto frame = native_calendar::parse_timeframe(timeframe);
        const auto cell = frame ? native_calendar::interval_containing(*hours, *frame, row_ms) : std::nullopt;
        if (!cell || cell->open_ms < *close || row_ms >= cell->last_traded_close_ms) return bar;
        return LateRequestBar{cell->open_ms, cell->last_traded_close_ms, cell->last_traded_close_ms, false, true};
    }
    // The bars count on from the last one of the day.
    const auto trading_days = scoped_trading_days();
    if (const auto last = trading_days.listed_bar(*close - 1, timeframe, syminfo_.timezone, syminfo_.session))
        bar.open = last->open;
    const auto width = seconds * 1000;
    bar.open += (row_ms - bar.open) / width * width;
    bar.rows_end = bar.open + width;
    if (bar.open >= *close) bar.close = bar.rows_end;
    return bar;
}

std::optional<source::LateRequestBar> source::PineStrategyHost::late_request_bar(
        const TimeframeAggregator& requested, const std::string& timeframe, std::int64_t row_ms,
        bool ahead) const {
    if (!requested.is_active() || ahead_of_early_close(row_ms)) return std::nullopt;
    if (requested.calendar_period() == CalendarPeriod::NONE)
        return late_request_bar(timeframe, requested.target_seconds(), row_ms, ahead);
    if (!has_late_rows() || made_of_chart_days(&timeframe)) return std::nullopt;
    const auto close = passed_early_close(row_ms);
    if (!close) return std::nullopt;
    const auto trading_days = scoped_trading_days();
    return LateRequestBar{*close, *close, *close, requested.takes(row_ms, row_ms)};
}

std::optional<source::LateRequestBar> source::PineStrategyHost::late_request_row(
        const TimeframeAggregator& requested, const std::string& timeframe, std::int64_t row_ms,
        bool ahead) const {
    const auto late = late_request_bar(requested, timeframe, row_ms, ahead);
    if (late || !beside_the_hours(requested, row_ms)) return late;
    return LateRequestBar{row_ms, row_ms, row_ms, true};
}

bool source::PineStrategyHost::beside_the_hours(const TimeframeAggregator& requested, std::int64_t row_ms) const {
    using Days = internal::TradingCalendarScope;
    const auto seconds = requested.input_seconds();
    if (requested.calendar_period() == CalendarPeriod::NONE || foreign_context_ || seconds <= 0
        || seconds >= script_tf_seconds_ || script_tf_seconds_ >= kSecPerDay) return false;
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    const auto trading_days = scoped_trading_days(true);
    if (Days::takes_bar(requested, row_ms, seconds, tz, session, requested.holds_every_date())
        || !counts_for_request(requested, row_ms)) return false;
    const auto chart = NativeExecutionConsumer::bound(*this).script_calendar_interval(row_ms);
    const auto opens = chart ? Days::opens_inside(
        chart->open_ms, (chart->next_period_open_ms - chart->open_ms) / 1000, tz, session) : std::nullopt;
    return !opens || row_ms >= *opens;
}

Bar source::PineStrategyHost::up_to_early_close(
        const Bar& row, const std::string& rows, const TimeframeAggregator& requested,
        const std::string& timeframe) const {
    auto finer = scheduler_.retained_input();
    const std::string* finer_tf = &input_tf_;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    if (aux_security_feed_enabled()) {
        finer = {aux_security_bars_.data(), aux_security_bars_.size()};
        finer_tf = &security_input_tf_;
    }
#endif
    if (rows == *finer_tf || !has_late_rows()) return row;
    const auto from = [&](std::int64_t ms) {
        return std::lower_bound(finer.begin(), finer.end(), ms,
            [](const Bar& bar, std::int64_t time) { return bar.timestamp < time; });
    };
    const auto* at = from(row.timestamp);
    const auto* const end = from(row.timestamp + std::int64_t{1000} * internal::tf_to_clock_seconds(rows));
    if (at >= end) return row;
    const auto last = std::prev(end)->timestamp;
    const auto late = late_request_bar(requested, timeframe, last);
    if (!late || late->takes(last)) return row;
    const auto* const behind = from(late->rows_end);
    if (at >= behind) return row;
    Bar early = *at;
    early.timestamp = row.timestamp;
    for (++at; at < behind; ++at) {
        early.high = std::max(early.high, at->high);
        early.low = std::min(early.low, at->low);
        early.close = at->close;
        early.volume += at->volume;
    }
    return early;
}

source::LateRequestRows source::PineStrategyHost::late_request_rows(
        const TimeframeAggregator& requested, const std::string& timeframe, bool ahead) const {
    LateRequestRows asks;
    asks.beside = [this, &requested](std::int64_t row_ms) { return beside_the_hours(requested, row_ms); };
    if (!has_late_rows(true)) return asks;
    asks.bar = [this, &requested, &timeframe, ahead](std::int64_t row_ms) {
        return late_request_bar(requested, timeframe, row_ms, ahead);
    };
    asks.early_part = [this, &requested, &timeframe](const Bar& row, const std::string& rows) {
        return up_to_early_close(row, rows, requested, timeframe);
    };
    return asks;
}

bool source::PineStrategyHost::waits_for_chart_bar(
        const TimeframeAggregator& requested, const std::string& timeframe,
        std::int64_t row_ms, std::int64_t chart_open) const {
    const auto close = passed_early_close(row_ms);
    if (!close || chart_open >= *close) return false;
    // A row can be a requested bar itself.
    if (!requested.is_active()) return true;
    const auto bar = late_request_bar(requested, timeframe, row_ms);
    return bar && bar->takes(row_ms) && !bar->ended_early();
}

bool source::PineStrategyHost::waits_for_chart_bar(const SecurityEvalState& state, std::int64_t row_ms) const {
    if (ahead_of_early_close(row_ms) || !has_late_rows()) return false;
    // The rows of an array gather in its buffer (publish_lower_tf_range).
    const auto& pine = pine_security_state(state.sec_id);
    if (pine.lookahead_on || pine.lower_tf_array_requested || !finer_timeframe(state.tf, script_tf_)) return false;
    if (scheduler_uses_aux_security_feed()) {
        const auto* calling = scheduler_.current_script_bar();
        return calling && waits_for_chart_bar(state.aggregator, state.tf, row_ms, calling->timestamp);
    }
    const auto chart = NativeExecutionConsumer::bound(*this).script_calendar_interval(row_ms);
    return chart && waits_for_chart_bar(state.aggregator, state.tf, row_ms, chart->open_ms);
}

bool source::PineStrategyHost::waits_for_chart_bar(
        PineRuntimeSecurityCursor& cursor, std::int64_t row_ms,
        std::optional<std::int64_t> chart_open) const {
    if (cursor.chart_timeframe != script_tf_) return false;
    if (cursor.lookahead_on)  // only a run that keeps its rows has them once more
        return !cursor.lower_array && chart_open && runtime_contexts().history_enabled()
            && waits_behind_first_bar(cursor, row_ms, *chart_open);
    if (cursor.lower_array) {
        const auto trading_days = scoped_trading_days(true);
        const auto &tz = syminfo_.timezone, &session = syminfo_.session;
        // The print at the close makes no element of its own.
        if (trading_days.holds_chart_open(row_ms, tz, session)
            && !trading_days.closing_print(row_ms, tz, session)) return false;
        return behind_days_close(cursor.timeframe, cursor.aggregator.is_active()
                ? cursor.aggregator.bucket_open_ms(row_ms) : row_ms, chart_open.value_or(row_ms),
            [&](std::int64_t at) { return array_row_from(cursor.timeframe, at); });
    }
    if (evening_waits(cursor, row_ms)) return true;
    if (ahead_of_early_close(row_ms) || !has_late_rows()
        || !finer_timeframe(cursor.timeframe, script_tf_)) return false;
    return waits_for_chart_bar(cursor.aggregator, cursor.timeframe, row_ms,
        chart_open ? *chart_open : NativeExecutionConsumer::bound(*this).chart_bar_opening(
            row_ms, internal::tf_to_clock_seconds(input_tf_)));
}

bool source::PineStrategyHost::evening_waits(const PineRuntimeSecurityCursor& cursor, std::int64_t row_ms) const {
    if (native_security_feeds_.empty() || cursor.period_ != CalendarPeriod::DAY || !native_aggregates_input_bars()
        || tf_multiplier(cursor.timeframe) != 1 || calendar_period_for(script_tf_) < CalendarPeriod::WEEK) return false;
    const auto* const file = official_bars(cursor.timeframe);
    if (!file) return false;
    using Days = internal::TradingCalendarScope;
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    const auto trading_days = scoped_trading_days();
    const auto day = Days::usual_day(row_ms, tz, session);
    if (!day || row_ms < day->close || !Days::evening_until(row_ms, tz, session, true)) return false;
    const auto next = std::upper_bound(file->begin(), file->end(), row_ms,
        [](std::int64_t ms, const Bar& bar) { return ms < bar.timestamp; });
    return next != file->begin() && std::prev(next)->timestamp >= day->close;
}

source::PineScheduler::InputView source::PineStrategyHost::known_request_rows(const std::string& input) const {
    const auto chart = scheduler_.retained_input();
    auto rows = input == input_tf_ ? chart
        : input == script_tf_ && !chart_bars_.empty() ? chart_bar_rows() : PineScheduler::InputView{};
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    if (aux_security_finer_feeding_ || (aux_security_finer_feed_enabled()
                                        && input == aux_security_finer_feed_->timeframe())) {
        const auto& finer = aux_security_finer_feed_->rows();
        rows = {finer.data(), finer.size()};
    } else if (aux_security_feed_enabled() && input == security_input_tf_) {
        rows = {aux_security_bars_.data(), aux_security_bars_.size()};
    }
#endif
    if (!historical_tail_enabled() || chart.empty()) return rows;
    auto forming = chart.back().timestamp;
    if (const auto bar = NativeExecutionConsumer::bound(*this).script_calendar_interval(forming))
        forming = std::min(forming, bar->open_ms);
    const auto* end = std::lower_bound(rows.begin(), rows.end(), forming,
        [](const Bar& bar, std::int64_t ms) { return bar.timestamp < ms; });
    return {rows.data(), static_cast<std::size_t>(end - rows.begin())};
}

const Bar* source::PineStrategyHost::known_row_behind(
        const std::string& input, const std::string& timeframe, std::int64_t row_ms) const {
    const auto behind = [&](PineScheduler::InputView rows) {
        return std::upper_bound(rows.begin(), rows.end(), row_ms,
            [](std::int64_t ms, const Bar& held) { return ms < held.timestamp; });
    };
    const auto rows = known_request_rows(input);
    const auto* row = behind(rows);
    if (row == rows.end()) row = nullptr;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    if (aux_security_feed_enabled() && !finer_timeframe(timeframe, script_tf_)) {
        const auto bars = request_chart().rows;
        const PineScheduler::InputView chart{bars.data(), bars.size() - historical_tail_enabled()};
        for (const auto* bar = behind(chart);
             bar != chart.end() && (!row || bar->timestamp < row->timestamp); ++bar)
            if (aux_security_chart_begin_[static_cast<std::size_t>(bar - chart.begin())]
                    >= aux_security_bars_.size()) return bar;
    }
#else
    (void)timeframe;
#endif
    return row;
}

bool source::PineStrategyHost::chart_bar_ends_between(
        std::int64_t row_ms, std::int64_t next_ms, std::int64_t close,
        std::optional<std::int64_t> caller_close) const {
    if (calling_request()) caller_close = calling_inputs_end();
    if (caller_close) return close <= *caller_close && *caller_close <= next_ms;
    const auto& run = NativeExecutionConsumer::bound(*this);
    // Each row is a chart bar, or lies beside one.
    if (!run.joins_input()) return close <= row_ms + std::int64_t{1000} * script_tf_seconds_;
    const auto chart = run.script_inputs(row_ms);
    return chart && close <= chart->next_period_open_ms && chart->next_period_open_ms <= next_ms;
}

AggregatedBar source::PineStrategyHost::take_request_input(
        TimeframeAggregator& aggregator, const Bar& row, const std::string& input, const std::string& target,
        bool ahead, std::optional<int64_t> next, std::optional<int64_t> caller_close, bool confirmed,
        const SessionDates& dates, const std::string& timezone, const std::string& session,
        bool open_is_held, internal::KeptPeriods* kept, const CallingBar* calling) {
    const bool in_days = aggregator.calendar_period() != CalendarPeriod::NONE;
    if (in_days && !foreign_context_)
        if (const auto day = NativeExecutionConsumer::bound(*this).request_beside_left_out(
                aggregator, row, target, next)) return *day;
    // Over history feed_by_usual_opening has no bar.
    if (!calling && scheduler_.retains_stream()) {
        auto until = std::max(row.timestamp + aggregator.input_seconds() * 1000, caller_close.value_or(row.timestamp));
        if (next && *next > row.timestamp) until = std::min(until, *next);
        if (const auto bar = feed_by_usual_opening(aggregator, row, target, until)) return *bar;
    }
    std::optional<NativeDayPartitionScope> by_hours;
    if (leaves_out_chart_days(aggregator, row.timestamp)) by_hours.emplace(nullptr);
    // Within the day only a row behind an early close is a late one.
    if (!in_days && ahead_of_early_close(row.timestamp) && (!next || ahead_of_early_close(*next)))
        return aggregate_request_input(aggregator, row, input, target, next, caller_close, confirmed, dates,
                                       timezone, session, open_is_held, kept, calling);
    const auto late = late_request_row(aggregator, target, row.timestamp, ahead);
    const auto after = next ? late_request_row(aggregator, target, *next, ahead) : std::nullopt;
    const auto& bar = late ? late : after;
    if (!bar || !bar->takes(row.timestamp) || row.timestamp < bar->open) {
        // No bar of this length has a late row, and one that ends with the day is over.
        if (late)
            return aggregator.has_pending_bucket() && !late->goes_on
                ? aggregator.complete_pending_bucket() : AggregatedBar{aggregator.current(), false, 0};
        // Such a row behind this one tells nothing of its bar either, but the next one that counts. Nor does one
        // with a bar of its own.
        if (after && (after->own || !after->takes(*next))) {
            const auto rows = known_request_rows(input);
            const auto* counts = std::upper_bound(rows.begin(), rows.end(), *next,
                [](std::int64_t ms, const Bar& held) { return ms < held.timestamp; });
            counts = std::find_if(counts, rows.end(), [&](const Bar& held) {
                if (in_days && !counts_for_request(aggregator, held.timestamp)) return false;
                const auto its = late_request_row(aggregator, target, held.timestamp, ahead);
                return !its || (!its->own && its->takes(held.timestamp));
            });
            next = counts == rows.end() ? std::nullopt : std::optional<int64_t>(counts->timestamp);
        }
        return aggregate_request_input(aggregator, row, input, target, next, caller_close, confirmed, dates,
                                       timezone, session, open_is_held, kept, calling);
    }
    bool goes_on = next && bar->takes(*next);
    Bar taken = row;
    if (bar->ended_early() && confirmed) {
        // This row has come with the chart bar that reached the close.
        if (late && aggregator.merged_bars() && !aggregator.has_pending_bucket()
            && aggregator.current().timestamp == bar->open && known_row_behind(input, target, row.timestamp - 1))
            return {aggregator.current(), false, 0};
        if (goes_on && !known_request_rows(input).empty()
            && chart_bar_ends_between(row.timestamp, *next, bar->close, caller_close)) {
            for (const auto* later = known_row_behind(input, target, row.timestamp);
                 later && bar->takes(later->timestamp);
                 later = known_row_behind(input, target, later->timestamp)) {
                taken.high = std::max(taken.high, later->high);
                taken.low = std::min(taken.low, later->low);
                taken.close = later->close;
                taken.volume += later->volume;
            }
            goes_on = false;
        }
    }
    const auto end = std::max(row.timestamp + aggregator.input_seconds() * 1000,
                              caller_close.value_or(row.timestamp));
    // Such a bar of its own ends with the last row of its day, also ahead of its hours, and a row of a later day
    // tells which that is. A live run names the next one that is due, and another late one can come before it.
    const auto held = scheduler_.retained_input();
    const bool day_over = bar->own && next && !after
        && (!scheduler_.retains_stream() || (!held.empty() && *next <= held.back().timestamp));
    const bool over = !goes_on && (bar->ended_early() || end >= bar->close || day_over);
    auto result = aggregator.feed(taken, SessionPeriod{bar->open, bar->close}, over ? bar->close : bar->close - 1);
    // One that has been given out at the early close goes on with this row.
    if (over) result.is_complete = true;
    return result;
}

bool source::PineStrategyHost::request_bar_ended(
        const TimeframeAggregator& aggregator, const std::string& timeframe,
        std::int64_t chart_open, bool calendar_too) const {
    if (calendar_too ? !aggregator.has_pending_bucket() : !aggregator.has_pending_partial()) return false;
    const auto trading_days = scoped_trading_days();
    const auto known = chart_bar_known_until(chart_open);
    if (!known) return false;
    const auto open = aggregator.current().timestamp;
    auto until = chart_inputs_end(*known);
    // A row behind the close, such as a print at it, can open a bar inside the chart bar that
    // reaches the close. Its rows are those that this chart bar holds up to the end of its cell.
    if (open >= until) {
        const auto chart = NativeExecutionConsumer::bound(*this).script_calendar_interval(open);
        if (chart && chart->open_ms < until) until = chart->next_period_open_ms;
    }
    const auto close = calendar_period_for(timeframe) == CalendarPeriod::NONE ? own_close(open, timeframe)
        : timeframe_time_close(open, timeframe, "", "", timeframe, syminfo_.timezone, syminfo_.session);
    return end_of_bar(open, close, timeframe) <= until;
}

bool source::PineStrategyHost::requested_close_ahead(
        const TimeframeAggregator& aggregator, const std::string& timeframe, std::int64_t ms,
        std::int64_t end) const {
    // A live run has no day on file for a date that the hours leave out. The chart's own bar tells.
    const auto own = foreign_context_ ? std::nullopt
        : NativeExecutionConsumer::bound(*this).requested_bar_beside_left_out(aggregator, timeframe, ms);
    return own ? end < own->last_traded_close_ms : aggregator.close_ahead(ms, end);
}

// Rows end these bars in aggregate_request_input: the last row of the bar, or the first one
// behind it. Without a last row the bar is over all the same where its last trading day is,
// or where the hours cut it short.
bool source::PineStrategyHost::request_ends_without_row(
        const SecurityEvalState& state, std::int64_t chart_open) const {
    const auto& pine = pine_security_state(state.sec_id);
    const auto& aggregator = state.aggregator;
    // request_bar_ended answers for the finer bars within a day. Periods that are read
    // whole end by themselves.
    if (!aggregator.has_pending_bucket() || pine.lookahead_on || pine.lower_tf_use_input
        || (pine.calling_close_completes_partial && aggregator.calendar_period() == CalendarPeriod::NONE)
        || pine_native_fixed_security_clock(state) || reads_request_periods(state.tf, false)) return false;
    const auto trading_days = scoped_trading_days();
    const auto known = chart_bar_known_until(chart_open);
    const auto opening = aggregator.current().timestamp;
    // The days are the ones that its rows were put together by (pine_feed_security_eval_state).
    const detail::RequestedDayPartitionScope chart_days(
        NativeExecutionConsumer::bound(*this).pump_ambient(), chart_day_partition_,
        !trading_days.daily_feed() || session_grid_policy::night_leg_first(
            chart_day_partition_.session, chart_day_partition_.tz, opening));
    // A bar that opened behind an early close lasts to its own end.
    const auto late = late_request_bar(aggregator, state.tf, opening);
    if (!known || (late ? *known < late->close : requested_close_ahead(aggregator, state.tf, opening, *known)))
        return false;
    // The print at the close belongs to its day, and it can still come.
    if (aggregator.calendar_period() != CalendarPeriod::NONE && print_follows(*known)) return false;
    // The hours don't know every day with trading. While history holds a row of this bar behind
    // the chart bar, such as one of a weekend date in its week, the bar isn't over. Behind its
    // warmup a live run has the hours alone.
    const auto* next = history_row_from(aggregator, chart_inputs_end(*known));
    return !next || aggregator.bucket_open_ms(next->timestamp) != aggregator.bucket_open_ms(*known - 1);
}

const Bar* source::PineStrategyHost::history_row_from(
        const TimeframeAggregator& aggregator, std::int64_t at) const {
    const auto rows = scheduler_.retained_input();
    const auto* row = std::lower_bound(rows.begin(), rows.end(), at,
        [](const Bar& bar, std::int64_t ms) { return bar.timestamp < ms; });
    row = std::find_if(row, rows.end(),
        [&](const Bar& bar) { return counts_for_request(aggregator, bar.timestamp); });
    return row == rows.end() ? nullptr : row;
}

std::optional<std::int64_t> source::PineStrategyHost::array_row_from(
        const std::string& timeframe, std::int64_t at) const {
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    if (reads_feed_beside_chart(timeframe, true)) {
        const auto row = aux_security_bars_.lower_bound_time(at);
        if (row == aux_security_bars_.size()) return std::nullopt;
        return aux_security_bars_.timestamp(row);
    }
#endif
    const auto& contexts = runtime_contexts();
    const auto row = contexts.row(contexts.frontier_before(at));
    if (!row || row->timestamp < at) return std::nullopt;
    return row->timestamp;
}

bool source::PineStrategyHost::behind_days_close(
        const std::string& timeframe, std::int64_t open, std::int64_t calling_open,
        const std::function<std::optional<std::int64_t>(std::int64_t)>& row_from) const {
    if (tf_is_daily_or_higher(timeframe)) return false;
    const auto trading_days = scoped_trading_days(true);
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    const auto behind = [&](std::int64_t at) {
        using Days = internal::TradingCalendarScope;
        const bool counts = Days::holds_chart_open(at, tz, session);
        if (counts && !Days::closing_print(at, tz, session)) return false;
        const auto own = Days::corrected_day(at, tz, session);
        // The print at the close makes no element of its own. What trades on a day off goes on with the
        // next date, also behind that print.
        if (counts) return !(own && own->carried);
        // Only a close ahead of the usual one keeps what trades on behind it out of the array.
        const auto close = Days::passed_close(at, tz, session);
        if (!close) return false;
        const auto day = Days::listed_day(
            own ? own->date : internal::session_trading_date(*close, tz, session), tz, session);
        return day && day->bounds.close < day->usual_close;
    };
    if (!behind(open)) return false;
    const auto& chart = calling_timeframe();
    if (!tf_is_daily_or_higher(chart)) {
        // The bar that asks opens in the day, or behind its close as well. A requested bar from before
        // it lies in an earlier one.
        const auto* const calling = calling_request();
        const auto asks = foreign_context_ ? std::numeric_limits<std::int64_t>::max()
            : calling ? calling->open_ms : NativeExecutionConsumer::bound(*this).chart_bar_opening(
                calling_open, internal::tf_to_clock_seconds(input_tf_));
        const auto seconds = internal::tf_to_clock_seconds(chart);
        // An outer request of 30, 45 or 90 minutes had no bar there that could hold it (late_request_bar).
        if (calling && open < asks && seconds > 900 && seconds % 3600 != 0) return true;
        return !behind(open < asks ? session_intraday_bucket_open_ms(open, seconds, tz, session) : asks);
    }
    // A calling bar of a day or longer takes none that was over before it opened: the bar before it
    // has left that one out (publish_lower_tf_range).
    if (open + std::int64_t{1000} * internal::tf_to_clock_seconds(timeframe) <= calling_open) return true;
    // It opens behind that close itself in the same pause of the hours, as on a day that trades only
    // there. A date alone and the opening of a longer bar lie before that day. There the first
    // row from the day's opening on answers.
    const auto day = session_period_open_ms(open, tz, session, CalendarPeriod::DAY);
    if (calling_open < day) {
        const auto first = row_from(day);
        if (!first) return true;
        calling_open = *first;
    }
    // A stamp at the close isn't behind it.
    const auto next = session_covered_instant_ms(open, tz, session);
    return calling_open == next || session_covered_instant_ms(calling_open - 1, tz, session) != next;
}

std::optional<std::int64_t> source::PineStrategyHost::next_request_row(
        const TimeframeAggregator& aggregator, const std::string& timeframe, std::int64_t at,
        std::optional<std::int64_t> next) const {
    // A chart of days beside a finer feed is dated by its own bars, not by the rows of that feed.
    if (scheduler_uses_aux_security_feed() && !internal::tf_is_shorter_than_day(script_tf_)) return next;
    const auto rows = request_chart(timeframe).rows;
    const Bar* row = nullptr;
    const auto following = [&]() -> std::optional<std::int64_t> {
        row = row ? row + 1 : std::upper_bound(rows.begin(), rows.end(), *next,
            [](std::int64_t ms, const Bar& later) { return ms < later.timestamp; });
        if (row == rows.end()) return std::nullopt;
        return row->timestamp;
    };
    return next_for_request(aggregator, at, next, std::ref(following));
}

// The requested bar in progress ends with the inputs it has, exactly as a
// count / real-end / session-close completion would have ended it, and is
// published as one more completed requested-context bar. The aggregator marks
// it emitted: the next row of a later bucket starts a fresh one without
// re-emitting this one, and a later row of the same bucket merges without
// completing it again.
void source::PineStrategyHost::finish_pending_request_bar(SecurityEvalState& state, bool ended) {
    AggregatedBar tail = state.aggregator.complete_pending_partial();
    if (!tail.is_complete && !ended) return;
    PineSecurityEvalState& pine = pine_security_state(state.sec_id);
    // The warmup of a live run can have read this bar to its end already.
    if (!ended && pine.lookahead_on && pine.last_request_delivery.actual_complete
        && same_requested_bucket(state, tail.bar)) return;
    state.current_sub_bar_count = tail.sub_bar_count;
    substitute_native_security_bar(state, tail.bar);
    take_chart_days(state, tail.bar);
    pine.apply_heikin_ashi(tail.bar, true);
    state.eval_complete_count++;
    pine.last_published_label = tail.bar.timestamp;
    internal::AmbientEmaSeedingScope warmup(
        NativeExecutionConsumer::bound(*this).pump_ambient(), true);
    dispatch_pine_request(state, tail.bar, true, state.eval_complete_count - 1, true);
}

bool source::PineStrategyHost::shows_bar_once(const SecurityEvalState& state) const {
    const PineSecurityEvalState& pine = pine_security_state(state.sec_id);
    return pine.gaps_on && pine.lookahead_on
        && (pine.calling_open_latches_first || longer_than_chart(state.tf));
}

void source::PineStrategyHost::begin_request_chart_bar(
        SecurityEvalState& state, std::int64_t first_row_ms) {
    auto& pine = pine_security_state(state.sec_id);
    pine.chart_row_ms = first_row_ms;
    if (shows_bar_once(state)) {
        // A shorter bar that has come behind the script's calculation of the chart bar before is still this one's.
        if (pine.last_request_delivery.requested_slot <= pine.slot_before_chart
            || longer_than_chart(state.tf)) clear_security(state.sec_id);
    } else if (pine.gaps_on && !pine.lookahead_on && !pine.calling_close_completes_partial) {
        pine.slot_before_chart = pine.last_request_delivery.requested_slot;
    }
}

// As recorded on TradingView, the chart reads the latest requested bar
// that opened at or before the chart bar's timestamp. A daily stamp at
// 17:00 ET falls in the break before the 18:00 session. It reads the
// previous session's 16:45 ET bucket, which is Friday's on a Sunday stamp.
bool source::PineStrategyHost::opens_behind_chart_bar(
        const std::string& timeframe, std::int64_t opening_ms, std::int64_t chart_open_ms,
        std::int64_t first_row_ms) const {
    if (opening_ms <= chart_open_ms) return false;
    using Days = internal::TradingCalendarScope;
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    // A date that trades behind its hours alone opens with that evening. On a chart of days its bar begins with it,
    // too, also if it is stamped where these hours open, and ends with the last requested bar of the evening.
    if (tf_is_daily_or_higher(script_tf_)) {
        const auto trading_days = scoped_trading_days();
        if (Days::evening_until(first_row_ms, tz, session, true)) {
            const auto day = Days::usual_day(first_row_ms, tz, session);
            return !day || chart_open_ms < day->from;
        }
    }
    // The run's lists can open a day later than its hours do. A chart bar that began in these hours
    // begins with that day then, and with its first requested bar, also on a date that they leave out. Trading on
    // a day off opens no day in the lists. A stamp ahead of the hours, as above or at midnight, stays ahead of the day.
    const auto listed = [&]() -> std::optional<std::int64_t> {
        const auto trading_days = scoped_trading_days();
        const auto own = Days::corrected_day(first_row_ms, tz, session);
        if (own && !own->carried) return own->bounds.open;
        const auto* const dates = trading_dates();
        const auto* const day = dates ? dated_session(*dates, first_row_ms) : nullptr;
        return day ? std::optional(day->first) : std::nullopt;
    }();
    if (!listed || opening_ms > *listed) return true;
    const bool begins_in_hours = [&] {
        const NativeDayPartitionScope nominal(nullptr);
        const Days usual(nullptr, nullptr, nullptr);
        return Days::holds_extra_date(chart_open_ms, tz, session, true)
            && session_period_open_ms(*listed, tz, session, CalendarPeriod::DAY) <= chart_open_ms;
    }();
    if (!begins_in_hours) return true;
    // A bar that isn't shorter than the chart's is read from its opening on, in a live run as far as it has come.
    if (calendar_period_for(timeframe) != CalendarPeriod::NONE || !finer_timeframe(timeframe, script_tf_)) return false;
    // Of shorter ones it "reads one of the requested bars that close in the chart bar" (docs/pages/mtf.md). A first
    // one that goes on behind the chart bar comes with the next chart bar.
    const auto trading_days = scoped_trading_days();
    const auto end = chart_bar_end(first_row_ms);
    return end && end_of_bar(opening_ms, own_close(opening_ms, timeframe), timeframe) > *end;
}

std::int64_t source::PineStrategyHost::shown_chart_open(
        std::int64_t open_ms, std::int64_t first_row_ms) const {
    // The chart's own bar can be stamped before its session opens.
    open_ms = detail::run_consumer(*this).request_open_for(open_ms);
    if (calendar_period_for(script_tf_) == CalendarPeriod::NONE) return open_ms;
    if (script_tf_seconds_ == kSecPerDay) return opening_by_rows(open_ms, first_row_ms);
    // A chart bar of several days is dated by the first of them that traded.
    const NativeDayPartitionScope nominal(nullptr);
    const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
    return opening_by_rows(std::max(open_ms, session_period_open_ms(first_row_ms, syminfo_.timezone,
                                                                    syminfo_.session, CalendarPeriod::DAY)),
                           first_row_ms);
}

// Run the chart body before feeding this slice so it still sees the last
// bucket of the previous slice.
void source::PineStrategyHost::begin_request_slice(
        SecurityEvalState& state, std::int64_t opening_ms, std::int64_t chart_open_ms) {
    PineSecurityEvalState& pine = pine_security_state(state.sec_id);
    pine.slice_open_label = opening_ms;
    request_inputs(state).same_bar_until = std::numeric_limits<std::int64_t>::min();
    pine.first_bucket_published = pine.calling_open_latches_first
        && opens_behind_chart_bar(state.tf, opening_ms, chart_open_ms, pine.chart_row_ms);
    // With gaps on, a chart bar in which no finer bar closes has no value.
    if (pine.gaps_on && pine.calling_close_completes_partial) clear_security(state.sec_id);
}

void source::PineStrategyHost::feed_request_row(
        SecurityEvalState& state, const Bar& row, bool calling_bar_complete,
        std::optional<std::int64_t> next_ms, std::optional<std::int64_t> close_ms) {
    // The last step has looked the site up.
    auto& request = request_inputs(state);
    PineSecurityEvalState& pine = request.site ? *request.site : pine_security_state(state.sec_id);
    // A row that is held back takes no step, and the next one waits behind it.
    request.stepped = false;
    // The first trade only begins its input. A request with lookahead shows it
    // from now on, any other one takes the input once, when it is over.
    const bool input_runs = scheduler_.input_is_observed_ticks();
    const bool waits = waits_for_chart_bar(state, row.timestamp);
    // A chart bar of several days can go on behind the rows that wait. They come first then.
    if (!waits && !input_runs && !pine.deferred_aux.empty()
        && waits_for_chart_bar(state, pine.deferred_aux.back().bar.timestamp)) release_held_request_rows(state);
    if (waits || (input_runs && !pine.lookahead_on)) {
        if (!waits) clear_gapped_request(state, pine);
        pine.deferred_aux.push_back({row, next_ms, calling_bar_complete, request_active_caller_,
                                     request_active_chart_caller_});
        return;
    }
    if (!pine.calling_open_latches_first) {
        pine_feed_security_eval_state(state, row, calling_bar_complete, next_ms, close_ms, input_runs);
        return;
    }
    // The slice's first bucket can also end without a row that completes it.
    if (!pine.first_bucket_published && opens_later_period(state, row.timestamp))
        pine.first_bucket_published = true;
    if (pine.first_bucket_published) {
        // The latch is closed (the slice's first bucket is over, or none opens
        // at or before the calling bar's time): the rest of the slice follows
        // the chart body (release_held_request_rows). As recorded on
        // TradingView, the Friday bar after Thanksgiving reads the last
        // 3m bucket even if it holds just one minute. Finalize
        // and publish it first. lookahead_on evaluated it on its sub-bars, so
        // it rewrites that slot, for the caller it had then.
        if (pine.deferred_aux.empty()) {
            const std::uint64_t prior = pine.last_request_delivery.caller;
            PineRequestCallerScope caller_scope(
                *this, prior != 0 ? prior : request_active_caller_,
                prior != 0 ? prior : request_active_chart_caller_);
            finish_pending_request_bar(state);
        }
        pine.deferred_aux.push_back({row, next_ms, calling_bar_complete, request_active_caller_,
                                     request_active_chart_caller_});
        return;
    }
    const std::int64_t published_before = state.eval_complete_count;
    pine_feed_security_eval_state(state, row, calling_bar_complete, next_ms, close_ms, input_runs);
    // The slice's first bucket is published: a completion labelled at or after
    // the slice's first bucket open. An older label is the previous slice's
    // pending tail emitted on this boundary (the Thanksgiving 21:57 singleton
    // on Black Friday's first minute): it precedes this bar's first bucket in
    // the requested series and does not latch. A bucket before the request's
    // first bar isn't counted, but it is the slice's first one all the same.
    if ((state.eval_complete_count > published_before || pine.last_published_label < pine.first_bar_ms)
        && pine.last_published_label >= pine.slice_open_label)
        pine.first_bucket_published = true;
}

void source::PineStrategyHost::release_held_request_rows(SecurityEvalState& state, bool body_has_run) {
    PineSecurityEvalState& pine = pine_security_state(state.sec_id);
    if (const auto shown = pine.last_request_delivery;
        pine.lookahead_on && shown.actual_complete && !shown.publication) {
        // The input that ends this requested bar is over. The bar completes
        // the slot that the trades have shown, for the caller they had.
        PineRequestCallerScope caller_scope(*this, shown.caller, shown.caller);
        finish_pending_request_bar(state, true);
        pine.first_bucket_published = pine.calling_open_latches_first;
    }
    if (pine.deferred_aux.empty() || (pine.calling_open_latches_first && !body_has_run)) return;
    // Move the slice out first: feeding never re-enters the deferral, but the
    // buffer must not be appended to while it is walked.
    std::vector<DeferredAuxBar> held;
    held.swap(pine.deferred_aux);
    // Behind an early close the last ones of a finer request wait for the chart body.
    while (!body_has_run && !held.empty() && waits_for_chart_bar(state, held.back().bar.timestamp)) {
        pine.deferred_aux.insert(pine.deferred_aux.begin(), held.back());
        held.pop_back();
    }
    std::optional<std::int64_t> close;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    if (aux_security_feed_enabled()) close = aux_security_calling_close_ms();
    struct FinerFeeding {
        bool& active;
        const bool previous;
        FinerFeeding(bool& flag, bool now) : active(flag), previous(flag) { active = now; }
        ~FinerFeeding() { active = previous; }
    } feeding(aux_security_finer_feeding_, pine.finer_feed_served);
#endif
    for (const auto& d : held) {
        PineRequestCallerScope caller_scope(
            *this, d.input_caller != 0 ? d.input_caller : request_active_caller_,
            d.chart_caller != 0 ? d.chart_caller : request_active_chart_caller_);
        pine_feed_security_eval_state(state, d.bar, d.calling_bar_complete, d.next_input_ms, close);
    }
    // The next row can be held back again, so it doesn't rest on the steps of these.
    request_inputs(state).stepped = false;
}

int source::PineStrategyHost::chart_bars_asked_for(
        const std::vector<BarsAsked>& requests, std::int64_t declared) const {
    bool every_bar = false;
    std::int64_t most = 0;
    for (const auto& request : requests) {
        if (request.count && *request.count <= 0)
            throw coded<std::runtime_error>(
                RunFailureCode::pine_invalid_argument,
                {{"function", "request.security"}, {"argument", "RE10001"},
                 {"rule", "must_be_positive"}},
                run_error_bar_prefix() + "Invalid value of the 'calc_bars_count' argument ("
                    + std::to_string(*request.count)
                    + ") in the 'request.security' function. It must be > 0.");
        if (!request.chart_symbol || !is_chart_timeframe(request.timeframe)) continue;
        if (request.count) most = std::max(most, *request.count);
        else every_bar = true;
    }
    if (every_bar || most < declared) return 0;
    return static_cast<int>(std::min<std::int64_t>(most, std::numeric_limits<int>::max()));
}

bool source::PineStrategyHost::is_chart_timeframe(const std::string& timeframe) const {
    return timeframe.empty() || internal::same_timeframe(timeframe, script_tf_);
}

bool source::PineStrategyHost::request_waits_for_script(const SecurityEvalState& state) const {
    return scheduler_.before_last_bars() && is_chart_timeframe(state.tf)
        && !pine_security_state(state.sec_id).heikinashi;
}

bool source::PineStrategyHost::request_input_excluded(
        const SecurityEvalState& state, int64_t input_ms) const {
    return request_waits_for_script(state)
        || request_input_excluded(state.tf, input_ms, &state.aggregator,
                                  pine_security_state(state.sec_id).lookahead_on, state.feed_count != 0);
}

bool source::PineStrategyHost::request_input_excluded(
        const std::string& timeframe, int64_t input_ms,
        const TimeframeAggregator* aggregator, bool ahead, bool begun) const {
    // Once an ordered series has begun, later inputs belong to eligible bars.
    if (begun && !outside_request_data(input_ms)) return false;
    return outside_request_data(requested_open_ms(timeframe, input_ms, aggregator, ahead));
}

bool source::PineStrategyHost::request_input_excluded(
        const SecurityEvalState& state, int64_t input_ms, internal::BarGrid& excluded) const {
    return request_waits_for_script(state)
        || request_input_excluded(state.tf, input_ms, &state.aggregator,
                                  pine_security_state(state.sec_id).lookahead_on, state.feed_count != 0, excluded);
}

bool source::PineStrategyHost::request_input_excluded(
        const std::string& timeframe, int64_t input_ms, const TimeframeAggregator* aggregator,
        bool ahead, bool begun, internal::BarGrid& excluded) const {
    if (begun && !outside_request_data(input_ms)) return false;
    if (excluded.holds(input_ms)) return true;
    const auto open = requested_open_ms(timeframe, input_ms, aggregator, ahead);
    if (!outside_request_data(open)) return false;
    excluded.from = input_ms;
    excluded.until = same_period_until(timeframe, input_ms, open);
    return true;
}

bool source::PineStrategyHost::request_input_excluded(
        PineRuntimeSecurityCursor& cursor, int64_t input_ms) const {
    const bool begun = cursor.begun();
    if (begun && !outside_request_data(input_ms)) return false;
    const auto trading_days = scoped_trading_days();
    cursor.periods_.under(internal::TradingCalendarScope::mark(symbol_calendar_));
    return request_input_excluded(cursor.timeframe, input_ms, &cursor.aggregator, cursor.lookahead_on, begun,
                                  cursor.periods_.excluded);
}

// Up to where the inputs from `input_ms` on have the opening that requested_open_ms
// gave for it, `open`. `input_ms` itself where each has to be asked for.
int64_t source::PineStrategyHost::same_period_until(
        const std::string& timeframe, int64_t input_ms, int64_t open) const {
    const auto unit = calendar_period_for(timeframe);
    const auto request = native_calendar::parse_timeframe(timeframe);
    if (unit == CalendarPeriod::NONE || !request || foreign_context_
        || (unit == CalendarPeriod::DAY && request->count() > 1)) return input_ms;
    const auto& tz = syminfo_.timezone;
    const auto& session = syminfo_.session;
    const auto trading_days = scoped_trading_days();
    const auto single = internal::TradingCalendarScope::corrected_day(input_ms, tz, session);
    auto until = internal::TradingCalendarScope::unchanged_until(input_ms, tz, session);
    // The instants of a listed day belong to one week or month, unless an official
    // daily feed cuts them otherwise.
    if (!symbol_calendar_.empty()) {
        const auto* day = dated_session(symbol_calendar_, input_ms);
        if (!day) return input_ms;
        const auto group = internal::TradingPeriod::at(input_ms, tz, session, unit, request->count());
        if (group && group->next_open) until = std::min({until, *group->last_close, *group->next_open});
        return std::min(until, day->second);
    }
    // So do those of a usual session day of one window, or of one window of several, as long
    // as no other official daily bar begins.
    const auto& hours = session_flag_calendar_;
    if (single || !hours || hours->dated() || open >= input_ms) return input_ms;
    if (hours->windows().size() > 1) {
        // A Friday's evening counts for Monday, whose own opening lies behind it.
        std::pair<int64_t, int64_t> window{input_ms, input_ms};
        (void)native_calendar::in_session(*hours, input_ms, native_calendar::window_calendar_memo(*hours), &window);
        until = std::min(until, window.second);
    } else if (session_covered_instant_ms(input_ms, tz, session) != input_ms) {
        return input_ms;
    }
    if (const auto* daily = trading_days.daily_feed(); daily && !daily->empty())
        until = std::min(until, native_day_partition_until(*daily, input_ms));
    if (unit != CalendarPeriod::DAY) {
        // The first known print can move the opening of a week or a month.
        bool printed = false, finer = false;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
        finer = !aux_security_bars_.empty();
        const auto row = aux_security_bars_.lower_bound_time(open);
        printed = row < aux_security_bars_.size() && aux_security_bars_.timestamp(row) <= input_ms;
#endif
        const int official = requested_feed_index(native_security_feeds_, timeframe);
        if (!printed && (finer || official >= 0)) return input_ms;
        if (official >= 0) {
            // A finer bar may not count. An official one can still come then, with its label.
            const auto& bars = native_security_feeds_[static_cast<std::size_t>(official)].rows();
            const auto next = std::upper_bound(bars.begin(), bars.end(), input_ms,
                [](int64_t at, const Bar& bar) { return at < bar.timestamp; });
            if (next != bars.end()) until = std::min(until, next->timestamp);
        }
    }
    return std::min(until, session_period_close_ms(input_ms, tz, session, CalendarPeriod::DAY));
}

// Where the hours open the week or the month of the day on file at `ms`, if they leave out the date
// of that day, such as a Saturday, but name an earlier one in the period. Nothing where such a date
// `can_go_on` into the next one and does so: then its week and its month are those of that one. The chart's
// own days can show that next one as a day off. Then it stands apart.
static std::optional<int64_t> opened_by_earlier_date(
        const internal::TradingCalendarScope& days, const native_calendar::SessionCalendar& hours,
        const native_calendar::Timeframe& request, int64_t ms, bool can_go_on,
        const std::string& tz, const std::string& session) {
    using Period = internal::TradingPeriod;
    using ExtraDay = Period::ExtraDay;
    const auto kind = [&](int64_t date) { return Period::extra_day(date, tz, session); };
    const auto left_out = [&](int64_t date) { return kind(date) != ExtraDay::none; };
    const auto goes_on = [&](int64_t date) {
        if (kind(date) != ExtraDay::goes_on) return false;
        const auto* const shown = Period::charted_days(tz, session);
        const int at = shown ? native_day_partition_index(*shown, ms) : -1;
        const auto next = static_cast<std::size_t>(at + 1);
        return at < 0 || next >= shown->trade_day.size() || Period::first_requested_day(*shown, next) < next;
    };
    const auto date = days.held_trading_date(ms);
    if (!date || !left_out(*date) || (can_go_on && goes_on(*date))) return std::nullopt;
    const auto period = native_calendar::period_of_day(hours, request.unit(), request.count(), *date,
        internal::WeekCount::each_year, native_calendar::window_calendar_memo(hours));
    if (!period) return std::nullopt;
    auto first = period->first_date;
    while (first < *date && left_out(first)) ++first;
    return first < *date ? std::optional<int64_t>(period->open) : std::nullopt;
}

int64_t source::PineStrategyHost::requested_open_ms(
        const std::string& timeframe, int64_t input_ms,
        const TimeframeAggregator* aggregator, bool ahead) const {
    const auto request = native_calendar::parse_timeframe(timeframe);
    if (!request) return input_ms;
    const auto& tz = syminfo_.timezone;
    const auto& session = syminfo_.session;
    const auto trading_days = scoped_trading_days();
    // A row of a day or longer is read in the session that its stamp stands for.
    if (!request->is_fixed())
        input_ms = aggregator && aggregator->is_active() ? aggregator->input_instant_ms(input_ms)
            : day_instant(input_ms, tz, session);
    const auto* dates = trading_dates();
    const auto* day = dates ? dated_session(*dates, input_ms) : nullptr;
    if (day) {
        if (const auto bounds = dated_period(*dates, input_ms, *request, tz, session))
            return bounds->open;
    }
    if (request->is_fixed()) {
        const auto grid = aggregator ? aggregator->bucket_open_ms(input_ms)
            : session_intraday_bucket_open_ms(input_ms, request_clock_seconds(timeframe),
                                              tz, session);
        return session_covered_instant_ms(grid, tz, session);
    }
    const auto unit = calendar_period_for(timeframe);
    if (unit == CalendarPeriod::DAY && request->count() == 1) {
        const auto filed = internal::TradingCalendarScope::corrected_day(input_ms, tz, session);
        if (const auto early = internal::TradingCalendarScope::early_open(input_ms, tz, session, filed)) return *early;
        if (filed && !filed->carried) return filed->bounds.open;
    }
    // A counted-day partition already identifies the first trading date
    // of the group, including the part before the first loaded input.
    if (unit == CalendarPeriod::DAY && request->count() > 1 && aggregator
        && aggregator->has_native_periods()) return aggregator->bucket_open_ms(input_ms);

    // A calendar can identify the opening session even when its final
    // close is not listed yet. A clipped daily feed, in contrast, may
    // begin partway through that session.
    if (day) {
        if (const auto group = internal::TradingPeriod::at(input_ms, tz, session,
                                                           unit, request->count()))
            return group->open;
    }
    // The hours count Friday's evening for Monday, also in front of a Saturday that trades. But the
    // week and the month of that night and that day are the Saturday's own: they began before it. With
    // lookahead a chart of days, weeks or months goes by its own bars, and there it can go on into
    // Monday's, unless the exchange's own weeks and months say it.
    const bool can_go_on = ahead && calendar_period_for(script_tf_) != CalendarPeriod::NONE
        && !(aggregator && aggregator->has_native_periods());
    const auto began = unit >= CalendarPeriod::WEEK && !foreign_context_ && session_flag_calendar_
        ? opened_by_earlier_date(trading_days, *session_flag_calendar_, *request, input_ms, can_go_on, tz, session)
        : std::nullopt;
    auto instant = began.value_or(input_ms);
    if (const auto* daily = began ? nullptr : trading_days.daily_feed()) {
        const auto index = native_day_partition_index(*daily, input_ms);
        if (index >= 0) {
            // Date a merged session by its last traded instant. Its label
            // may be in the preceding break or before a holiday.
            instant = internal::partition_day_close_ms(*daily, static_cast<std::size_t>(index)) - 1;
        }
    }
    const auto covered = internal::TradingCalendarScope::counted_at(instant, tz, session);
    // An input before the open or behind the close is in the week or month of the day before it, also
    // where the session behind it opens the next one, and so is a day's bar that is stamped at its own
    // close. Several of them go by that session.
    if (!began && aggregator && unit >= CalendarPeriod::WEEK && request->count() == 1 && covered != input_ms
        && aggregator->period_changes(input_ms, covered))
        return aggregator->bucket_open_ms(input_ms);
    const auto foreign = foreign_context_
        ? native_calendar::parse_session(session, tz, native_calendar::as_written) : std::nullopt;
    const auto& calendar = foreign_context_ ? foreign : session_flag_calendar_;
    if (!calendar) return input_ms;
    const auto period = native_calendar::interval_containing(*calendar, *request, *request, covered,
                                                             internal::WeekCount::each_year);
    if (!period) return input_ms;
    int64_t open = internal::TradingCalendarScope::evening_open(input_ms, period->eligible_open_ms, tz, session);
    // The calendar knows the usual hours alone. Hours that a call gave the input's date can
    // begin before these, and those of the period's first date open the period: time() counts
    // both.
    const auto has_own_hours = [&](int64_t ms) {
        const auto listed = internal::TradingCalendarScope::corrected_day(ms, tz, session);
        return listed && !listed->carried;
    };
    if (unit != CalendarPeriod::DAY && (has_own_hours(input_ms) || has_own_hours(open)))
        open = timeframe_time(covered, timeframe, "", "", "1", tz, session);
    // Neither do the hours know a Monday whose night trades on Sunday.
    open = opening_by_rows(open);
    if (foreign_context_ || unit == CalendarPeriod::DAY) return open;
    // A holiday can move the first session. Trust the first print only if
    // the same feed has a bar before the period opened. Otherwise the feed
    // may just start late. Try the finer bars first, then the official labels.
    // A late print within that session does not move its open.
    const auto print_in = [&](const std::vector<Bar>& bars) -> std::optional<int64_t> {
        const auto first = std::lower_bound(bars.begin(), bars.end(), open,
            [](const Bar& bar, int64_t at) { return bar.timestamp < at; });
        if (first == bars.begin() || first == bars.end() || first->timestamp > input_ms)
            return std::nullopt;
        return first->timestamp;
    };
    std::optional<int64_t> print;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    const auto row = aux_security_bars_.lower_bound_time(open);
    if (row > 0 && row < aux_security_bars_.size()) {
        const auto stamp = aux_security_bars_.timestamp(row);
        if (stamp <= input_ms) print = stamp;
    }
#endif
    if (!print) {
        const int official = requested_feed_index(native_security_feeds_, timeframe);
        if (official >= 0)
            print = print_in(native_security_feeds_[static_cast<std::size_t>(official)].rows());
        // Its label may be in the break before the session.
        if (print) print = session_covered_instant_ms(*print, tz, session);
    }
    if (!print && outside_request_data(open)) {
        // The list of days names the sessions that were off and the hours of single dates.
        const auto listed = internal::TradingCalendarScope::corrected_day(open, tz, session);
        if (listed && (listed->carried || listed->hours != session)) open = std::max(open, listed->bounds.open);
        // The bars show an off session too: its part behind the start has none, and the
        // chart begins in the evening of its date. That part needs room for a chart bar,
        // since an earlier one is missing anyway. Data that begin on a later date may just
        // have been cut there.
        static const auto one_day = *native_calendar::parse_timeframe("D");
        const auto hours = native_calendar::interval_containing(*calendar, one_day, open);
        const auto close = listed ? listed->bounds.close : hours ? hours->last_traded_close_ms : open;
        const auto chart = request_chart();
        const auto width = internal::tf_to_clock_seconds(chart.timeframe) * int64_t{1000};
        if (outside_request_data(open) && width > 0 && close - width >= security_data_start_ms_) {
            const auto& input = chart.rows;
            const auto first = std::lower_bound(input.begin(), input.end(), open,
                [](const Bar& bar, int64_t at) { return bar.timestamp < at; });
            // A daily bar of its own shows that the session traded.
            const auto* daily = trading_days.daily_feed();
            const int held = daily ? native_day_partition_index(*daily, close - 1) : -1;
            const bool traded = held >= 0
                && internal::partition_day_close_ms(*daily, static_cast<std::size_t>(held)) > open;
            if (!traded && first != input.end() && first->timestamp >= close
                && session_close_date(first->timestamp + 1, tz) == session_close_date(close, tz))
                print = session_covered_instant_ms(first->timestamp, tz, session);
        }
    }
    if (print) {
        const NativeDayPartitionScope session_only(nullptr);
        open = std::max(open, session_period_open_ms(*print, tz, session, CalendarPeriod::DAY));
    }
    return open;
}

bool source::PineStrategyHost::straddles_chart_bars(const std::string& timeframe) const {
    return calendar_period_for(timeframe) == CalendarPeriod::NONE
        && straddles_chart_bars(request_clock_seconds(timeframe));
}

bool source::PineStrategyHost::straddles_chart_bars(std::int64_t seconds) const {
    return script_tf_seconds_ > 0 && seconds > script_tf_seconds_ && seconds % script_tf_seconds_ != 0
        && calendar_period_for(script_tf_) == CalendarPeriod::NONE;
}

// A chart bar of a day or less lies in one day, in one week and in one month.
bool source::PineStrategyHost::opens_inside_chart_bars(const std::string& timeframe) const {
    return straddles_chart_bars(timeframe)
        || (calendar_period_for(script_tf_) != CalendarPeriod::NONE && script_tf_seconds_ != kSecPerDay
            && longer_than_chart(timeframe));
}

bool source::PineStrategyHost::longer_than_chart(const std::string& timeframe) const {
    return longer_timeframe(timeframe, script_tf_)
        || (calendar_period_for(script_tf_) == CalendarPeriod::WEEK
            && calendar_period_for(timeframe) == CalendarPeriod::DAY
            && tf_to_seconds(timeframe) == tf_to_seconds(script_tf_)
            && finer_timeframe(security_input_tf_, script_tf_));
}

bool source::PineStrategyHost::cuts_chart_bars(const std::string& timeframe) const {
    // Each row of a shorter chart asks this.
    if ((script_tf_seconds_ > 0 && script_tf_seconds_ <= kSecPerDay) || foreign_context_
        || !scheduler_uses_aux_security_feed() || !opens_inside_chart_bars(timeframe)) return false;
    const auto chart = native_calendar::parse_timeframe(script_tf_);
    const auto requested = native_calendar::parse_timeframe(timeframe);
    return !chart || !requested || native_calendar::compatibility(*chart, *requested).pairing
        != native_calendar::TimeframePairing::SameUnitMultiple;
}

bool source::PineStrategyHost::takes_whole_chart_bars(const std::string& timeframe) const {
    if (chart_bars_.empty() || foreign_context_ || !native_aggregates_input_bars()) return false;
    return is_chart_timeframe(timeframe)
        || (longer_timeframe(timeframe, script_tf_) && !opens_inside_chart_bars(timeframe));
}

// Rows that divide the request each lie in one of its periods, and a feed of the requested
// timeframe holds the periods. Without either whole chart bars are put together. With
// lookahead they are read here too, to the end of the period. A multiple of the chart
// needs this only for a bar that opens in a break. A batch run holds all its rows. A stream
// takes them as they come, by the rules of a finer request (validate_security_timeframes).
bool source::PineStrategyHost::reads_request_periods(const std::string& timeframe, bool lookahead) const {
    if (scheduler_.retains_stream()) return false;
    const int requested = request_clock_seconds(timeframe);
    if (!straddles_chart_bars(timeframe) && (lookahead || !request_delivery_stack_.empty()
        || script_tf_seconds_ <= 0 || requested <= script_tf_seconds_ || !session_grid_policy::opens_in_break(
            syminfo_.session, syminfo_.timezone, requested * std::int64_t{1000}))) return false;
    const int row = request_clock_seconds(security_input_tf_);
    return lookahead || (row > 0 && requested % row == 0)
        || requested_feed_index(native_security_feeds_, timeframe) >= 0;
}

// A request inside another one in a stream keeps the run's own bars: no finer
// bars come after its start.
const std::string& source::PineStrategyHost::runtime_request_rows(
        const std::string& timeframe, bool lookahead) const {
    const bool whole = takes_whole_chart_bars(timeframe);
    if (!calling_request()) {
        const bool periods = reads_request_periods(timeframe, lookahead);
        if (periods && scheduler_uses_aux_security_feed()) return security_input_tf_;
        return whole && !is_chart_timeframe(timeframe) ? script_tf_ : periods ? security_input_tf_ : input_tf_;
    }
    if (scheduler_.retains_stream()) return input_tf_;
    if (whole) return script_tf_;
    if (rows_divide(input_tf_, timeframe)) return input_tf_;
    if (rows_divide(security_input_tf_, timeframe)) return security_input_tf_;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    if (aux_security_feed_enabled() && aux_security_finer_feed_enabled()
        && rows_divide(aux_security_finer_feed_->timeframe(), timeframe)) return aux_security_finer_feed_->timeframe();
#endif
    return input_tf_;
}

bool source::PineStrategyHost::pine_native_fixed_security_clock(
        const SecurityEvalState& state) const {
    // A finer evaluator cadence may divide the request even though the
    // observable chart does not. The merge class is a property of the chart.
    // With lookahead read_request_periods reads whole periods instead.
    return native_fixed_security_clock(state)
        && straddles_chart_bars(state.aggregator.target_seconds())
        && !pine_security_state(state.sec_id).lookahead_on;
}

void source::PineStrategyHost::pine_begin_native_fixed_chart(
        SecurityEvalState& state, std::int64_t chart_open) {
    auto& pine = pine_security_state(state.sec_id);
    if (pine.native_gap_chart_open == chart_open) return;
    pine.native_gap_chart_open = chart_open;
    // With lookahead begin_request_chart_bar has taken the value away.
    if (pine.gaps_on && !pine.lookahead_on) clear_security(state.sec_id);
}

// Partial candles read the last completed body without moving it.
void source::PineStrategyHost::apply_heikin_ashi(
        Bar& bar, bool complete, bool& seeded, double& previous_open, double& previous_close) {
    const double close = (bar.open + bar.high + bar.low + bar.close) / 4.0;
    const double open = seeded ? (previous_open + previous_close) / 2.0
                               : (bar.open + bar.close) / 2.0;
    bar.high = std::max(bar.high, std::max(open, close));
    bar.low = std::min(bar.low, std::min(open, close));
    bar.open = open;
    bar.close = close;
    if (complete) {
        previous_open = open;
        previous_close = close;
        seeded = true;
    }
}

void source::PineSecurityEvalState::apply_heikin_ashi(Bar& bar, bool complete) {
    if (heikinashi)
        PineStrategyHost::apply_heikin_ashi(bar, complete, ha_seeded, ha_prev_open, ha_prev_close);
}

void source::PineStrategyHost::pine_drain_native_fixed_security(
        SecurityEvalState& state, std::int64_t horizon_ms,
        std::int64_t input_ms, std::optional<std::int64_t> next_input_ms) {
    auto& pine = pine_security_state(state.sec_id);
    internal::AmbientEmaSeedingScope warmup(
        NativeExecutionConsumer::bound(*this).pump_ambient(), true);
    while (auto completed = next_native_fixed_security_bar(
               state, horizon_ms, input_ms, next_input_ms)) {
        Bar bar = completed->bar;
        if (outside_request_data(bar.timestamp)) continue;
        pine.apply_heikin_ashi(bar, true);
        state.current_sub_bar_count = completed->sub_bar_count;
        ++state.eval_complete_count;
        pine.last_published_label = bar.timestamp;
        dispatch_pine_request(state, bar, true, state.eval_complete_count - 1, true);
    }
}

void source::PineStrategyHost::scheduler_finish_native_fixed_security(const Bar& chart_bar) {
    if (std::none_of(security_eval_states_.begin(), security_eval_states_.end(),
            [this](const auto& state) {
                return pine_native_fixed_security_clock(state)
                    && state.fixed_clock.cursor_ms.has_value();
            })) return;
    const auto horizon = chart_bar_known_until(chart_bar.timestamp);
    if (!horizon) return;
    for (auto& state : security_eval_states_) {
        const auto& pine = pine_security_state(state.sec_id);
        if (!pine_native_fixed_security_clock(state)
            || pine.no_loaded_bars || !state.fixed_clock.cursor_ms) continue;
        pine_begin_native_fixed_chart(state, chart_bar.timestamp);
        pine_drain_native_fixed_security(state, *horizon);
    }
}

void source::PineStrategyHost::dispatch_partial_request(
        SecurityEvalState& state, Bar bar, bool ends_with_input) {
    auto& pine = pine_security_state(state.sec_id);
    // Regular hours that open inside a chart bar show from the next one on.
    const auto period = state.aggregator.calendar_period();
    if ((takes_regular_hours(period) || shown_by_stamp(period, bar.timestamp))
        && shown_while_forming(state.aggregator, bar.timestamp) > chart_opening(state)) return;
    // Transform a copy so later observations still fold into the raw bar.
    pine.apply_heikin_ashi(bar, false);
    ++state.eval_partial_count;
    dispatch_pine_request(state, bar, false, state.eval_complete_count, ends_with_input);
}

static constexpr auto opens_before = [](const Bar& bar, std::int64_t ms) { return bar.timestamp < ms; };

// All of these rows as one bar, with the stamp of the first.
static Bar joined_rows(const Bar* row, const Bar* const end) {
    Bar bar = *row;
    while (++row != end) {
        bar.high = std::max(bar.high, row->high);
        bar.low = std::min(bar.low, row->low);
        bar.close = row->close;
        bar.volume += row->volume;
    }
    return bar;
}

std::int64_t source::PineStrategyHost::reads_file_until(
        NativeSecurityFeed& feed, const std::string& timeframe, bool lookahead, std::int64_t chart_open,
        const internal::TradingCalendarScope& trading_days, std::optional<std::int64_t>& chart_end) const {
    const auto& rows = feed.rows();
    const bool own = is_chart_timeframe(timeframe);
    // With lookahead the script reads the bar that opened last by the chart bar's
    // opening. Without it a bar belongs to the chart bar in which it closes. The
    // bars before it enter the requested history in the same feed order.
    auto until = chart_open;
    if (lookahead) {
        // The stamp of a chart of days can lie before that opening, as midnight does.
        const auto bar = shows_chart_stamps(timeframe)
            ? NativeExecutionConsumer::bound(*this).script_calendar_interval(until) : std::nullopt;
        if (bar) until = std::max(until, opening_behind_stamp(*bar));
        until = opening_by_rows(until);
        // The last one by then hasn't opened yet if it is stamped behind that opening. The chart's own
        // timeframe has the chart bar.
        const auto next = std::upper_bound(rows.begin(), rows.end(), until,
            [](std::int64_t ms, const Bar& bar) { return ms < bar.timestamp; });
        if (next != rows.begin() && !own) {
            const auto open = std::prev(next)->timestamp;
            if (opened_by_stamp(calendar_period_for(timeframe), open).value_or(open) > until) until = open - 1;
        }
        return until;
    }
    if (!chart_end) {
        chart_end = chart_bar_end(chart_open).value_or(na<std::int64_t>());
        // A bar behind an early close belongs to the next chart bar (waits_for_chart_bar).
        if (is_na(*chart_end) || !passed_early_close(*chart_end)) chart_end = chart_inputs_end(*chart_end);
    }
    until = *chart_end;
    // The bar that opened last by then, on file or beside it.
    static const std::vector<std::int64_t> none;
    const auto& beside = own ? none : openings_beside(feed);
    // Without a list of all trading days a week or a month of the chart closes with the hours of its last day.
    // An evening behind that, such as a Saturday's, lies in the chart bar that the run joins from its rows.
    if (symbol_calendar_.empty() && calendar_period_for(script_tf_) >= CalendarPeriod::WEEK
        && native_aggregates_input_bars()) {
        const auto behind = std::lower_bound(beside.begin(), beside.end(), until);
        const auto chart = behind == beside.end() ? std::nullopt
            : NativeExecutionConsumer::bound(*this).script_calendar_interval(chart_open);
        if (chart && *behind < chart->next_period_open_ms) until = chart->next_period_open_ms;
    }
    const auto filed = std::lower_bound(rows.begin(), rows.end(), until, opens_before);
    const auto made = std::lower_bound(beside.begin(), beside.end(), until);
    if (filed == rows.begin() && made == beside.begin()) return until;
    const auto open = made == beside.begin() ? std::prev(filed)->timestamp
        : filed == rows.begin() ? *std::prev(made) : std::max(std::prev(filed)->timestamp, *std::prev(made));
    // The days on file say for which date a night counts, as for the requested days that are
    // put together from rows.
    const detail::RequestedDayPartitionScope chart_days(
        NativeExecutionConsumer::bound(*this).pump_ambient(), chart_day_partition_,
        calendar_period_for(timeframe) == CalendarPeriod::DAY && chart_dates_requests(trading_days, open));
    const auto close = end_of_bar(open, own_close(open, timeframe), timeframe);
    // The hours can end the last bar of a short day behind that day. Only a
    // bar that goes on in the next chart bar has to wait. Outside the hours
    // that one begins where the chart bar ends.
    const auto bar = close > until
        ? NativeExecutionConsumer::bound(*this).script_calendar_interval(until - 1) : std::nullopt;
    if (bar && (close > bar->next_period_open_ms || bar->last_traded_close_ms <= bar->open_ms)) return open;
    const auto unit = calendar_period_for(timeframe);
    if (own || unit < CalendarPeriod::WEEK) return until;

    // The hours don't know every date that trades. A week isn't over, either, while a later chart bar holds
    // rows of it, such as those of a Saturday in the chart's next month.
    using Days = internal::TradingCalendarScope;
    const auto given = rows_beside_file();
    const auto row_unit = calendar_period_for(given.timeframe);
    const auto seconds = request_clock_seconds(given.timeframe);
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    const Days by_date(nullptr, &symbol_calendar_, &syminfo_, early_openings());
    const NativeDayPartitionScope by_rows(nullptr);
    const auto instant = [&](const Bar& row) {
        return row_unit == CalendarPeriod::NONE ? row.timestamp
            : std::max(row.timestamp, internal::TradingPeriod::row_instant(row.timestamp, row_unit, tz, session,
                                                                          own_row_stamps()));
    };
    const auto& run = NativeExecutionConsumer::bound(*this);
    const auto chart = run.script_calendar_interval(chart_open);
    const auto* const later = std::find_if(
        std::lower_bound(given.rows.begin(), given.rows.end(), until, opens_before), given.rows.end(),
        [&](const Bar& row) {
            // A row of a day or longer shows by itself that its date trades, also where it is stamped at a close.
            if (row_unit == CalendarPeriod::NONE && !Days::holds_bar(row.timestamp, seconds, tz, session, false, true)
                && !Days::holds_evening(row.timestamp, tz, session)) return false;
            // The chart bar's own last row can have the very stamp with which the chart bar ends.
            const auto holder = run.script_calendar_interval(row.timestamp);
            return chart && holder && holder->open_ms != chart->open_ms;
        });
    // Behind the next bar of the file or beside it the row belongs to that one.
    if (later == given.rows.end() || (filed != rows.end() && filed->timestamp <= instant(*later))
        || (made != beside.end() && *made <= instant(*later))) return until;
    const auto first_date = [&](std::int64_t ms) {
        return internal::joined_period(internal::session_period_key(ms, tz, session, CalendarPeriod::DAY), unit,
                                       tf_multiplier(timeframe)).first;
    };
    return first_date(instant(*later)) == first_date(internal::TradingPeriod::file_instant(open, unit, tz, session))
        ? open : until;
}

void source::PineStrategyHost::publish_native_intrabar_requests(const Bar& chart) {
    const auto trading_days = scoped_trading_days();
    std::optional<std::int64_t> chart_end;
    for (auto& state : security_eval_states_) {
        auto& pine = pine_security_state(state.sec_id);
        if (!pine.uses_native_intrabar_feed()) continue;
        const auto count = state.feed_count;
        if (pine.takes_chart_bar()) {
            feed_whole_request_row(state, pine, chart);
        } else {
            // Native preparation clears the indices of non-aggregating sites.
            if (state.native_feed_index < 0)
                state.native_feed_index = requested_feed_index(native_security_feeds_, state.tf);
            const auto index = static_cast<std::size_t>(state.native_feed_index);
            if (native_security_feeds_changed_ || index >= native_security_feeds_.size())
                throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                    "native security feeds changed during the run");
            auto& feed = native_security_feeds_[index];
            const auto& rows = feed.rows();
            const bool own = is_chart_timeframe(state.tf);
            const auto evening = own ? evening_bar(chart.timestamp, rows) : std::nullopt;
            auto until = reads_file_until(feed, state.tf, pine.lookahead_on, chart.timestamp, trading_days,
                                          chart_end);
            // Its own bar on file belongs to that chart bar, also where it is stamped when the evening opens.
            if (evening && !pine.lookahead_on) until = evening->bar.next_period_open_ms;
            else if (evening && evening->on_file) until = std::max(until, evening->on_file->timestamp);
            // A chart bar holds a date that nobody told of, such as a Saturday, together with the next one,
            // and the file can have a bar for each. In the chart's own timeframe they are one bar, too.
            if (own && !pine.lookahead_on) {
                const Bar* const end = std::lower_bound(rows.data(), rows.data() + rows.size(), until, opens_before);
                const Bar* const first = std::lower_bound(rows.data(), end, chart.timestamp, opens_before);
                if (end - first > 1) {
                    feed_native_request_rows(state, pine, rows, chart.timestamp, false);
                    feed_whole_request_row(state, pine, joined_rows(first, end));
                    pine.last_published_label = end[-1].timestamp;
                }
            }
            if (own) feed_native_request_rows(state, pine, rows, until, pine.lookahead_on);
            else feed_file_and_rows(state, pine, feed, until, pine.lookahead_on);
            // In the chart's own timeframe a chart bar that the file lacks reads itself. So does, without
            // lookahead, a day, a week or a month that has none between two bars of the file, such as a stray
            // Sunday's. The file goes on from its own last bar: the next one can have opened by now.
            const auto reads_itself = [&] {
                return lacks_chart_bar(feed, chart) || (calendar_period_for(script_tf_) != CalendarPeriod::NONE
                    && (evening ? reads_evening(pine.lookahead_on) : !pine.lookahead_on)
                    && count > 0 && state.feed_count == count);
            };
            if (own && reads_itself()) {
                const auto label = state.feed_count ? pine.last_published_label : security_data_start_ms_;
                feed_whole_request_row(state, pine, chart);
                pine.last_published_label = label;
            }
        }
        if (pine.gaps_on && state.feed_count == count) clear_security(state.sec_id);
    }
}

void source::PineStrategyHost::install_official_periods(PineRuntimeSecurityCursor& cursor) const {
    if (native_security_feeds_.empty() || foreign_context_ || !cursor.aggregator.is_active()) return;
    // One of minutes counts from where the exchange's own bar opens its day, which can be late.
    if (cursor.period_ == CalendarPeriod::NONE && !chart_day_partition_.late_opens.empty())
        cursor.aggregator.set_native_day_opens(chart_day_partition_.late_opens);
    if (cursor.lower_array || cursor.period_ == CalendarPeriod::NONE) return;
    int feed = requested_feed_index(native_security_feeds_, cursor.timeframe);
    // A week or a month without bars of its own is made of the exchange's days.
    if (feed < 0 && cursor.period_ != CalendarPeriod::DAY) feed = requested_feed_index(native_security_feeds_, "D");
    if (feed < 0) return;
    const auto chart = request_chart().rows;
    const Bar* rows = chart.data();
    int count = static_cast<int>(chart.size());
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    if (aux_security_feed_enabled()) source_aux_security_input_view(rows, count);
#endif
    // The days that the script reads at this moment don't cut them.
    const auto trading_days = scoped_trading_days();
    const NativeDayPartitionScope usual(nullptr);
    const auto place = static_cast<std::size_t>(feed);
    const auto unit = calendar_period_for(native_security_feeds_[place].tf);
    const auto evenings = unit == CalendarPeriod::DAY && cursor.period_ > unit
        ? evenings_beside_days(place, rows, count) : std::vector<std::int64_t>{};
    const auto periods = native_feed_periods(place, rows, count, evenings);
    cursor.aggregator.set_native_periods(periods.stamps, periods.trade_instants, unit, report_scratch_directory(),
                                         evenings);
}

static constexpr auto opens_behind = [](std::int64_t ms, const Bar& bar) { return ms < bar.timestamp; };

void source::PineStrategyHost::take_official_prices(const PineRuntimeSecurityCursor& cursor, Bar& bar) const {
    if (native_security_feeds_.empty() || foreign_context_) return;
    const bool of_chart = is_chart_timeframe(cursor.timeframe);
    int feed = requested_feed_index(native_security_feeds_, cursor.timeframe);
    // The chart's own weeks and months stay as they are.
    const bool of_days = feed < 0 && cursor.period_ >= CalendarPeriod::WEEK && !of_chart;
    if (of_days) feed = requested_feed_index(native_security_feeds_, "D");
    if (feed < 0) return;
    const auto& file = native_security_feeds_[static_cast<std::size_t>(feed)];
    const Bar* const begin = file.rows().data();
    const Bar* const behind = begin + file.rows().size();
    const auto opens_before = [](const Bar& row, std::int64_t ms) { return row.timestamp < ms; };
    const auto trading_days = scoped_trading_days();
    const Bar *first = behind, *end = behind;
    // A chart bar that is a row of the run shows its stamp, and the bars on file have the stamps of such rows
    // (stamped_as_rows).
    const bool joins = native_aggregates_input_bars();
    if (of_chart && !calling_request()) {
        const auto chart = NativeExecutionConsumer::bound(*this).script_calendar_interval(bar.timestamp);
        if (!chart) return;
        first = std::lower_bound(begin, behind, chart->open_ms, opens_before);
        end = std::lower_bound(first, behind, chart->next_period_open_ms, opens_before);
        // A bar on file counts for the session that opens behind its stamp. With hours of its own a date can open
        // later than it is stamped, and so does the chart bar.
        const auto counts_from = [&](const Bar& row, std::int64_t ms) {
            return joins
                && internal::TradingCalendarScope::counted_at(row.timestamp, syminfo_.timezone, syminfo_.session) >= ms;
        };
        while (end != first && counts_from(end[-1], chart->next_period_open_ms)) --end;
        while (first != begin && counts_from(first[-1], chart->open_ms)) --first;
        // With lookahead a chart bar shows the bar at its opening.
        if (cursor.lookahead_on && first != end) end = first + 1;
    } else {
        const auto &tz = cursor.timezone, &session = cursor.session;
        // An instant and the opening of its period: by the list, else by the exchange's own bars.
        struct Label {
            std::int64_t at, open;
            bool listed;
        };
        const auto label = [&](std::int64_t at) -> Label {
            const auto listed = symbol_calendar_.empty() || !cursor.requested_ ? std::nullopt
                : dated_period(symbol_calendar_, at, *cursor.requested_, tz, session);
            return {at, listed ? listed->open : cursor.aggregator.bar_label_ms(at), listed.has_value()};
        };
        // The stamps of days, weeks and months are the aggregator's own periods.
        const auto label_of = [&](const Bar& row) {
            const auto at = row.timestamp;
            if (cursor.aggregator.has_native_periods()) return label(at);
            return label(cursor.period_ == CalendarPeriod::NONE
                             ? internal::TradingCalendarScope::trades_from(at, tz, session)
                             : session_covered_instant_ms(at, tz, session));
        };
        // The list can end inside a week that these bars begin later than the list does. Then the two openings of
        // the week differ, and these bars say that it is one (prepare_native_security_feeds has the same rule).
        const auto same_period = [&](const Label& one, const Label& other) {
            return one.open == other.open || (cursor.period_ > CalendarPeriod::DAY && one.listed != other.listed
                && cursor.aggregator.bucket_open_ms(one.at) == cursor.aggregator.bucket_open_ms(other.at));
        };
        const auto rows = request_chart(cursor.timeframe).rows;
        auto its = label(bar.timestamp);
        // The first day on file can open later on its date than the hours say. Beside rows of a day its stamp can carry
        // that date alone.
        if (internal::opens_late(its.open, cursor.aggregator.input_instant_ms(begin->timestamp), rows.data(),
                                 static_cast<int>(rows.size()), tz, session))
            its = label_of(*begin);
        first = std::lower_bound(begin, behind, its.open, opens_before);
        // From one day to the next one on file, as long as they are of this period.
        auto last = its;
        const auto goes_on = [&](const Bar& row) {
            const auto now = label_of(row);
            const bool same = same_period(last, now);
            if (same) last = now;
            return same;
        };
        while (first != begin && goes_on(first[-1])) --first;
        last = its;
        for (end = first; end != behind && goes_on(*end);) ++end;
        while (first != end && outside_request_data(first->timestamp)) ++first;
        // Where the rows go on in this week or month behind the exchange's last day, they make all of it.
        if (of_days && end == behind && !file.behind.empty() && same_period(last, label(file.behind.front()))) return;
    }
    // By the list a day can open later than its bar on file does. It can also open behind the usual opening, and still
    // ahead of the row with which the chart bar opens. Then its date finds the bar, on either side of this opening.
    if (first == end && joins && cursor.period_ == CalendarPeriod::DAY && !cursor.aggregator.several_days()
        && !calling_request()) {
        // The days on file last up to the opening of the next one, so the time ahead of a late opening is still the day
        // before there. The hours alone tell its date, or the listed day that holds both.
        const NativeDayPartitionScope by_hours(nullptr);
        const auto date_of = [&](std::int64_t ms) {
            return internal::session_period_key(ms, cursor.timezone, cursor.session, CalendarPeriod::DAY);
        };
        const auto of_this_date = [&](const Bar& row) {
            const auto* const listed = dated_session(symbol_calendar_, row.timestamp);
            const bool same = date_of(row.timestamp) == date_of(bar.timestamp)
                || (listed && listed == dated_session(symbol_calendar_, bar.timestamp));
            return same && std::abs(row.timestamp - bar.timestamp) < std::int64_t{1000} * kSecPerDay
                && !outside_request_data(row.timestamp);
        };
        first = end = std::upper_bound(begin, behind, bar.timestamp, opens_behind);
        if (first != begin && of_this_date(first[-1])) --first;
        else if (end != behind && of_this_date(*end)) ++end;
    }
    if (first == end) return;
    const auto opening = bar.timestamp;
    // Of two bars for one period the later one has its final prices.
    bar = of_days || of_chart ? joined_rows(first, end) : end[-1];
    bar.timestamp = opening;
}

void source::PineStrategyHost::take_chart_days(const SecurityEvalState& state, Bar& bar) const {
    if (!scheduler_uses_aux_security_feed() || foreign_context_ || state.native_feed_index >= 0
        || !state.aggregator.several_days() || !internal::same_timeframe(script_tf_, "1D")) return;
    const auto requested = native_calendar::parse_timeframe(state.tf);
    const auto label = [&](std::int64_t at) {
        const auto listed = symbol_calendar_.empty() || !requested ? std::nullopt
            : dated_period(symbol_calendar_, at, *requested, syminfo_.timezone, syminfo_.session);
        return listed ? listed->open : state.aggregator.bar_label_ms(at);
    };
    // The stamp of a day can lie ahead of its session, and behind the first finer row of its bar.
    const auto label_of = [&](const Bar& row) {
        return label(state.aggregator.input_instant_ms(row.timestamp, script_tf_));
    };
    auto now = pine_security_state(state.sec_id).chart_row_ms;
    if (const auto* const chart = scheduler_.current_script_bar()) now = std::max(now, chart->timestamp);
    const auto days = request_chart().rows;
    const auto its = label(bar.timestamp);
    const Bar* end = std::upper_bound(days.begin(), days.end(), now, opens_behind);
    while (end != days.begin() && label_of(end[-1]) > its) --end;
    const Bar* first = end;
    while (first != days.begin() && label_of(first[-1]) == its) --first;
    if (first == end) return;
    const auto opening = bar.timestamp;
    bar = joined_rows(first, end);
    bar.timestamp = opening;
}

bool source::PineStrategyHost::reads_beside_file(const PineRuntimeSecurityCursor& cursor, Bar& chart) {
    if (native_security_feeds_.empty() || foreign_context_ || calling_request()
        || calendar_period_for(script_tf_) != CalendarPeriod::NONE || !is_chart_timeframe(cursor.timeframe))
        return true;
    const int place = requested_feed_index(native_security_feeds_, cursor.timeframe);
    if (place < 0) return true;
    auto& feed = native_security_feeds_[static_cast<std::size_t>(place)];
    const auto& file = feed.rows();
    const auto open = chart.timestamp;
    const auto next = std::lower_bound(file.begin(), file.end(), open, opens_before);
    const bool on_file = next != file.end()
        && (next->timestamp == open || next->timestamp < chart_bar_end(open).value_or(open));
    if (on_file || opens_at(feed, open)) return true;
    if (next == file.begin() || std::prev(next)->timestamp <= cursor.slot_open) return false;
    chart = *std::prev(next);
    return true;
}

void source::PineStrategyHost::feed_earlier_official_bars(
        PineRuntimeSecurityCursor& cursor, const PineRuntimeSecurityCursor::Delivery& publish) {
    if (cursor.lower_array || !official_bars(cursor.timeframe)) return;
    const auto rows = request_chart(cursor.timeframe).rows;
    if (rows.empty()) return;
    // Those of the requested bar that holds the first row come with it (pine_feed_security_eval_state).
    const auto until = [&, row = rows.front().timestamp] {
        const auto trading_days = scoped_trading_days();
        const auto chart = is_chart_timeframe(cursor.timeframe)
            ? NativeExecutionConsumer::bound(*this).script_calendar_interval(row) : std::nullopt;
        return chart ? chart->open_ms : cursor.aggregator.is_active() ? cursor.aggregator.bucket_open_ms(row) : row;
    }();
    // An evaluation can change the feeds, so each bar is looked up anew.
    for (auto from = security_data_start_ms_; const auto* bars = official_bars(cursor.timeframe);) {
        const auto next = std::lower_bound(bars->begin(), bars->end(), from,
            [](const Bar& bar, std::int64_t ms) { return bar.timestamp < ms; });
        if (next == bars->end() || next->timestamp >= until) break;
        from = next->timestamp + 1;
        publish(Bar(*next), true);
    }
    // The first bar that the rows make is the first one of the run all the same.
    cursor.slot_open = std::numeric_limits<std::int64_t>::min();
}

bool source::PineStrategyHost::reads_file_alone(const PineRuntimeSecurityCursor& cursor) const {
    return cursor.no_loaded_bars && !cursor.lower_array && !foreign_context_ && !calling_request()
        && requested_feed_index(native_security_feeds_, cursor.timeframe) >= 0;
}

void source::PineStrategyHost::feed_from_file(
        PineRuntimeSecurityCursor& cursor, std::int64_t input_ms, bool own_bar,
        const std::function<void()>& begin_chart, const PineRuntimeSecurityCursor::Delivery& publish) {
    auto open = input_ms;
    if (!own_bar && native_aggregates_input_bars()) {
        const auto& run = NativeExecutionConsumer::bound(*this);
        const auto chart = run.script_calendar_interval(input_ms);
        if (!chart) return;
        open = run.chart_open_for(chart->open_ms);
    }
    if (cursor.chart_open == open) return;  // one more input of the same chart bar
    cursor.chart_open = open;
    cursor.sub_bar_index = 0;
    begin_chart();
    const auto until = [&] {
        const auto trading_days = scoped_trading_days();
        const auto place = requested_feed_index(native_security_feeds_, cursor.timeframe);
        std::optional<std::int64_t> chart_end;
        return reads_file_until(native_security_feeds_[static_cast<std::size_t>(place)], cursor.timeframe,
                                cursor.lookahead_on, open, trading_days, chart_end);
    }();
    // An evaluation can change the feeds, so each bar is looked up anew.
    for (const auto* bars = official_bars(cursor.timeframe); bars && cursor.next_row < bars->size();
         bars = official_bars(cursor.timeframe)) {
        const Bar bar = (*bars)[cursor.next_row];
        if (cursor.lookahead_on ? bar.timestamp > until : bar.timestamp >= until) break;
        ++cursor.next_row;
        if (!request_input_excluded(cursor.timeframe, bar.timestamp, &cursor.aggregator, cursor.lookahead_on,
                                    cursor.begun())) publish(bar, true);
    }
}

void source::PineStrategyHost::feed_native_request_rows(
        SecurityEvalState& state, PineSecurityEvalState& pine, const std::vector<Bar>& rows,
        int64_t boundary, bool inclusive) {
    auto row = state.feed_count
        ? std::upper_bound(rows.begin(), rows.end(), pine.last_published_label, opens_behind)
        : std::lower_bound(rows.begin(), rows.end(), security_data_start_ms_, opens_before);
    while (row != rows.end() && (inclusive ? row->timestamp <= boundary : row->timestamp < boundary)) {
        if (feed_whole_request_row(state, pine, *row++) && native_security_feeds_changed_)
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                "native security feeds changed during the run");
    }
}

source::PineStrategyHost::RequestChart source::PineStrategyHost::rows_beside_file() const {
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    if (aux_security_feed_enabled())
        return {{aux_security_bars_.data(), aux_security_bars_.size()}, security_input_tf_};
#endif
    return {scheduler_.retained_input(), input_tf_};
}

source::PineStrategyHost::RequestChart source::PineStrategyHost::rows_ahead(const std::string& timeframe) const {
    if (!cuts_chart_bars(timeframe)) return request_chart(timeframe);
    const auto feed = rows_beside_file();
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    if (auto* const run = detail::timeframe_change_state(*this)) {
        if (!run->rows_ahead) {
            auto& rows = run->rows_ahead.emplace();
            const auto chart = request_chart().rows, inside = rows_in_chart();
            const Bar* row = inside.begin();
            for (std::size_t at = 0; at < std::min(chart.size(), aux_security_chart_begin_.size()); ++at) {
                if (aux_security_chart_begin_[at] < feed.rows.size()) continue;
                const Bar* const until = std::lower_bound(row, inside.end(), chart[at].timestamp,
                    [](const Bar& bar, std::int64_t ms) { return bar.timestamp < ms; });
                rows.insert(rows.end(), row, until);
                rows.push_back(chart[at]);
                row = until;
            }
            if (!rows.empty()) rows.insert(rows.end(), row, inside.end());
        }
        if (!run->rows_ahead->empty())
            return {{run->rows_ahead->data(), run->rows_ahead->size()}, feed.timeframe};
    }
#endif
    return {rows_in_chart(), feed.timeframe};
}

source::PineScheduler::InputView source::PineStrategyHost::rows_in_chart() const {
    const auto rows = rows_beside_file().rows;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    if (aux_security_feed_enabled() && aux_security_chart_begin_.size()) {
        // Mostly the last chart bar has some of them.
        auto bars = aux_security_chart_begin_.size();
        while (bars > 0 && aux_security_chart_begin_[bars - 1] >= rows.size()) --bars;
        const auto end = bars > 0 ? static_cast<std::size_t>(aux_security_chart_end_[bars - 1]) : std::size_t{0};
        return {rows.data(), std::min(end, rows.size())};
    }
#endif
    return rows;
}

std::size_t source::PineStrategyHost::known_ahead(PineScheduler::InputView rows, bool of_feed) const {
    if (!historical_tail_enabled() || rows.empty()) return rows.size();
    if (!of_feed) return rows.size() - 1;
    const auto forming = first_row_ahead(request_chart().rows.back().timestamp);
    const auto* const row = std::lower_bound(rows.begin(), rows.end(), forming,
        [](const Bar& bar, std::int64_t ms) { return bar.timestamp < ms; });
    return static_cast<std::size_t>(row - rows.begin());
}

std::int64_t source::PineStrategyHost::first_row_ahead(std::int64_t chart_open) const {
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    const auto chart = request_chart().rows;
    const auto next = std::upper_bound(chart.begin(), chart.end(), chart_open,
        [](std::int64_t ms, const Bar& bar) { return ms < bar.timestamp; });
    const auto place = static_cast<std::size_t>(next - chart.begin());
    if (place > 0 && place <= aux_security_chart_begin_.size()
        && aux_security_chart_begin_[place - 1] < aux_security_bars_.size())
        return aux_security_bars_.timestamp(aux_security_chart_begin_[place - 1]);
#endif
    return chart_open;
}

void source::PineStrategyHost::feed_file_and_rows(
        SecurityEvalState& state, PineSecurityEvalState& pine, NativeSecurityFeed& feed,
        int64_t boundary, bool inclusive) {
    const auto& file = feed.rows();
    // The bars of the file that open before it come first.
    const auto take = [&](const Bar& bar) {
        feed_native_request_rows(state, pine, file, bar.timestamp, false);
        if (feed_whole_request_row(state, pine, bar) && native_security_feeds_changed_)
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                "native security feeds changed during the run");
    };
    const auto rows = rows_beside_file();
    if (const auto unit = calendar_period_for(state.tf); unit != CalendarPeriod::NONE) {
        const auto& openings = openings_beside(feed);
        // A date with late bars alone has no opening among these. Its bars are in no requested bar, and not in
        // the one before it either. Where a night stands apart from the day, the rows tell the openings themselves.
        const auto own_rows = [&](const Bar* first, const Bar* end, std::int64_t open) {
            const auto &tz = syminfo_.timezone, &session = syminfo_.session;
            if (calendar_period_for(rows.timeframe) != CalendarPeriod::NONE
                || session_grid_policy::night_leg_first(session, tz, open)) return end;
            const internal::TradingCalendarScope by_date(nullptr, &symbol_calendar_, &syminfo_, early_openings());
            const NativeDayPartitionScope by_rows(nullptr);
            return std::partition_point(first, end, [&](const Bar& row) {
                return session_period_open_ms(row.timestamp, tz, session, unit) <= open;
            });
        };
        auto next = state.feed_count
            ? std::upper_bound(openings.begin(), openings.end(), pine.last_published_label) : openings.begin();
        while (next != openings.end() && (inclusive ? *next <= boundary : *next < boundary)) {
            const auto open = *next++;
            const auto filed = std::upper_bound(file.begin(), file.end(), open, opens_behind);
            auto until = filed == file.end() ? std::numeric_limits<std::int64_t>::max() : filed->timestamp;
            if (next != openings.end()) until = std::min(until, *next);
            const Bar* const first = std::lower_bound(rows.rows.begin(), rows.rows.end(), open, opens_before);
            const Bar* const end = own_rows(
                first, std::lower_bound(first, rows.rows.end(), until, opens_before), open);
            if (first == end) continue;
            Bar bar = joined_rows(first, end);
            bar.timestamp = open;
            take(bar);
        }
    } else {
        while (const auto bar = bar_beside_file(pine, state.tf, feed, boundary, inclusive)) take(*bar);
    }
    feed_native_request_rows(state, pine, file, boundary, inclusive);
}

const std::vector<Bar>& source::PineStrategyHost::dated_bars(const NativeSecurityFeed& feed) const {
    return internal::tf_is_shorter_than_day(input_tf_) ? feed.rows() : feed.bars;
}

const std::vector<std::int64_t>& source::PineStrategyHost::openings_beside(NativeSecurityFeed& feed) const {
    if (feed.beside) return *feed.beside;
    auto& beside = feed.beside.emplace();
    const auto given = rows_beside_file();
    const auto unit = calendar_period_for(feed.tf);
    const auto frame = native_calendar::parse_timeframe(feed.tf);
    // The rows don't show how many days, weeks or months a bar of several of them has.
    if (unit == CalendarPeriod::NONE || !frame || frame->count() > 1 || given.rows.empty()
        || !rows_divide(given.timeframe, feed.tf)) return beside;
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    const internal::TradingCalendarScope trading_days(nullptr, &symbol_calendar_, &syminfo_, early_openings());
    const NativeDayPartitionScope by_rows(nullptr);
    const auto& file = dated_bars(feed);
    const auto date_of = [&](std::int64_t ms) { return internal::session_period_key(ms, tz, session, unit); };
    const auto on_file = [&](const Bar& bar) {
        return date_of(internal::TradingPeriod::file_instant(bar.timestamp, unit, tz, session));
    };
    const auto first = on_file(file.front()), last = on_file(file.back());
    if (const auto row_unit = calendar_period_for(given.timeframe); row_unit != CalendarPeriod::NONE) {
        // The stamp of a daily row doesn't tell for which date a night apart from the day counts.
        if (session_grid_policy::night_leg_first(session, tz, given.rows.front().timestamp)) return beside;
        // A week or a month opens with the first of its days.
        const auto stamps = own_row_stamps();
        std::optional<std::int64_t> before;
        for (const Bar& row : given.rows) {
            const auto date = date_of(internal::TradingPeriod::row_instant(row.timestamp, row_unit, tz, session,
                                                                           stamps));
            if ((date < first || date > last) && (unit == CalendarPeriod::DAY || date != before))
                beside.push_back(row.timestamp);
            before = date;
        }
        return beside;
    }
    // A week and a month count a date that the hours leave out as the exchange's daily bars do.
    const auto of_days = std::find_if(native_security_feeds_.begin(), native_security_feeds_.end(),
        [](const auto& one) { return internal::native_feed_period(one.tf) == internal::daily_feed_period; });
    const auto* const daily = unit == CalendarPeriod::DAY || of_days == native_security_feeds_.end()
        ? nullptr : &of_days->rows();
    const auto openings = [&](std::optional<std::int64_t> behind, const Bar* end, std::optional<std::int64_t> stamp) {
        return internal::openings_behind(behind, unit, tz, session, symbol_calendar_, given.rows.data(),
                                         static_cast<int>(end - given.rows.begin()), CalendarPeriod::NONE,
                                         report_scratch_directory(), stamp, daily);
    };
    const Bar* const front = std::lower_bound(given.rows.begin(), given.rows.end(), file.front().timestamp,
                                              opens_before);
    beside = openings(std::nullopt, front, std::nullopt);  // no bar of the file lies before those
    while (!beside.empty() && date_of(beside.back()) >= first) beside.pop_back();
    const auto opened = file.back().timestamp, stamp = feed.bars.back().timestamp;
    const auto behind = openings(opened, given.rows.end(), stamp == opened ? std::nullopt : std::optional(stamp));
    beside.insert(beside.end(), behind.begin(), behind.end());
    return beside;
}

std::optional<Bar> source::PineStrategyHost::bar_beside_file(
        PineSecurityEvalState& pine, const std::string& timeframe, NativeSecurityFeed& feed,
        int64_t boundary, bool inclusive) {
    const auto given = rows_beside_file();
    const auto& rows = given.rows;
    // The next row to look at. The ones that are asked for lie near it.
    auto& at = pine.next_row;
    if (at >= rows.size()) return std::nullopt;
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    const auto length = feed.seconds * std::int64_t{1000};
    const auto last = inclusive ? boundary : boundary - 1;
    const auto& file = feed.rows();
    // The first bar of the file behind that row.
    auto later = std::upper_bound(file.begin(), file.end(), rows[at].timestamp, opens_behind);
    const auto row_from = [&](std::int64_t ms) {
        auto from = std::min(at + 1, rows.size());
        std::size_t width = 1;
        for (; from + width < rows.size() && rows[from + width].timestamp < ms; width *= 2) from += width;
        const Bar* const end = rows.begin() + std::min(from + width, rows.size());
        return static_cast<std::size_t>(std::lower_bound(rows.begin() + from, end, ms, opens_before) - rows.begin());
    };
    // time() of this timeframe tells to which bar a row belongs, and that it lies outside the hours.
    const auto opening = [&](std::size_t row) {
        return pine_time(rows[row].timestamp, timeframe, "", "", given.timeframe, tz, session);
    };
    while (at < rows.size()) {
        const auto ms = rows[at].timestamp;
        while (later != file.end() && later->timestamp <= ms) ++later;
        const auto filed = later == file.end() ? std::numeric_limits<std::int64_t>::max() : later->timestamp;
        const auto covered = later == file.begin() ? ms : std::min(std::prev(later)->timestamp + length, filed);
        if (covered <= ms) {
            // The bar that holds this row opens at most its own length before it. Nearly every row beside the
            // file lies at a time of day at which that has no bar, so time() is asked for the others alone.
            if (ms - length > last) break;
            if (const auto next = opens_from(feed, ms - length); next > ms) {
                at = row_from(next);
                continue;
            }
            if (!rows_divide(given.timeframe, timeframe)) break;
        }
        const auto open = covered > ms ? na<std::int64_t>() : opening(at);
        if ((is_na(open) ? ms : open) > last) break;
        if (is_na(open)) {
            // A bar of the file holds it, or the hours don't: up to the next bar, or the next session.
            at = row_from(covered > ms ? covered : session_covered_instant_ms(ms, tz, session));
            continue;
        }
        // The rows of a bar lie together.
        auto end = at + 1, beyond = row_from(open + length);
        if (opening(beyond - 1) == open) end = beyond;
        while (end < beyond) {
            const auto middle = end + (beyond - end) / 2;
            if (opening(middle) == open) end = middle + 1;
            else beyond = middle;
        }
        const auto latest = rows[end - 1].timestamp;
        // One that goes on in the next chart bar comes with that one, unless the script looks ahead.
        if (!inclusive && latest >= boundary) break;
        const auto from = std::exchange(at, filed <= latest ? row_from(filed) : end);
        if (filed <= latest || !opens_at(feed, open)) continue;
        Bar bar = joined_rows(rows.begin() + from, rows.begin() + end);
        bar.timestamp = open;
        return bar;
    }
    return std::nullopt;
}

static std::size_t minute_of_day(std::int64_t ms, const std::string& tz) {
    return static_cast<std::size_t>(pineforge::local_hour(ms, tz) * 60 + pineforge::local_minute(ms, tz));
}

bool source::PineStrategyHost::opens_at(NativeSecurityFeed& feed, int64_t ms) const {
    if (feed.times.none())
        for (const Bar& bar : feed.rows()) feed.times.set(minute_of_day(bar.timestamp, syminfo_.timezone));
    return feed.times.test(minute_of_day(ms, syminfo_.timezone));
}

int64_t source::PineStrategyHost::opens_from(NativeSecurityFeed& feed, int64_t ms) const {
    if (opens_at(feed, ms)) return ms;
    constexpr std::int64_t minute = 60'000;
    const auto& tz = syminfo_.timezone;
    const auto& times = feed.times;
    const auto now = minute_of_day(ms, tz);
    std::size_t ahead = 1;
    while (ahead < times.size() && !times.test((now + ahead) % times.size())) ++ahead;
    // Where the clocks change before that, the time of day goes on from another one.
    const auto from = ms - (ms % minute + minute) % minute;
    return std::max(ms + 1, std::min(from + static_cast<std::int64_t>(ahead) * minute, local_offset_until(ms, tz)));
}

bool source::PineStrategyHost::lacks_chart_bar(NativeSecurityFeed& feed, const Bar& chart) const {
    const auto& file = dated_bars(feed);
    const auto unit = calendar_period_for(script_tf_);
    if (unit == CalendarPeriod::NONE) {
        const auto open = chart.timestamp;
        const auto next = std::lower_bound(file.begin(), file.end(), open, opens_before);
        if (next != file.end() && (next->timestamp == open || next->timestamp < chart_bar_end(open).value_or(open)))
            return false;
        return opens_at(feed, open);
    }
    // The stamps of both can lie beside their sessions, as at midnight.
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    const auto date = [&](std::int64_t ms) { return internal::session_period_key(ms, tz, session, unit); };
    const auto on_file = [&](const Bar& bar) {
        return date(internal::TradingPeriod::file_instant(bar.timestamp, unit, tz, session));
    };
    const auto shown = date(dated_instant(chart.timestamp, tz, session));
    return shown < on_file(file.front()) || shown > on_file(file.back());
}

std::optional<source::PineStrategyHost::EveningBar> source::PineStrategyHost::evening_bar(
        std::int64_t chart_open, const std::vector<Bar>& file) const {
    if (!native_aggregates_input_bars() || foreign_context_ || calendar_period_for(script_tf_) != CalendarPeriod::DAY
        || tf_multiplier(script_tf_) != 1) return std::nullopt;
    const auto bar = NativeExecutionConsumer::bound(*this).script_calendar_interval(chart_open);
    // Ahead of the file and behind it nothing is missing there.
    if (!bar || file.empty() || bar->next_period_open_ms <= file.front().timestamp
        || file.back().timestamp < bar->open_ms) return std::nullopt;
    const auto rows = scheduler_.retained_input();
    const auto* const first = std::lower_bound(rows.begin(), rows.end(), bar->open_ms, opens_before);
    const auto trading_days = scoped_trading_days();
    if (first == rows.end() || first->timestamp >= bar->next_period_open_ms
        || !internal::TradingCalendarScope::evening_until(first->timestamp, syminfo_.timezone, syminfo_.session, true))
        return std::nullopt;
    const auto filed = std::lower_bound(file.begin(), file.end(), bar->open_ms, opens_before);
    return EveningBar{*bar, filed != file.end() && filed->timestamp < bar->next_period_open_ms ? &*filed : nullptr};
}

bool source::PineStrategyHost::feed_whole_request_row(
        SecurityEvalState& state, PineSecurityEvalState& pine, Bar bar) {
    // The rows of the bars before the script's first one are passed over for good.
    if (request_waits_for_script(state)) {
        ++state.feed_count;
        pine.last_published_label = bar.timestamp;
        return false;
    }
    // As for inputs, the open of the period decides. A clipped feed can
    // stamp its first row inside a day that was already open.
    if (request_input_excluded(state, bar.timestamp)) {
        if (!pine.takes_chart_bar() || calendar_period_for(state.tf) < CalendarPeriod::WEEK) return false;
        // The hours can date the first row of the chart's first week or month to the one before it, as they do
        // the evening ahead of a Friday off, which opens a Saturday that trades. The chart's own days know it,
        // and by them the data begin with that bar (set_request_data_start).
        const detail::RequestedDayPartitionScope chart_days(
            NativeExecutionConsumer::bound(*this).pump_ambient(), chart_day_partition_,
            chart_dates_requests(scoped_trading_days(), bar.timestamp));
        if (request_input_excluded(state.tf, bar.timestamp, nullptr, true, state.feed_count != 0)) return false;
    }
    pine.apply_heikin_ashi(bar, true);
    state.current_sub_bar_count = 1;
    ++state.feed_count;
    pine.last_published_label = bar.timestamp;
    internal::AmbientEmaSeedingScope warmup(
        NativeExecutionConsumer::bound(*this).pump_ambient(), true);
    dispatch_pine_request(state, bar, true, state.eval_complete_count++, true);
    return true;
}

void source::PineStrategyHost::feed_bars_without_rows(
        SecurityEvalState& state, PineSecurityEvalState& pine, std::int64_t from) {
    if (state.native_feed_index < 0 || !state.eval_complete_count) return;
    for (const Bar& bar : bars_without_rows(state.aggregator, state.tf, pine.last_published_label, from))
        if (feed_whole_request_row(state, pine, bar) && native_security_feeds_changed_)
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                "native security feeds changed during the run");
}

void source::PineStrategyHost::feed_bars_without_rows(
        const PineRuntimeSecurityCursor& cursor, std::int64_t from,
        const PineRuntimeSecurityCursor::Delivery& publish) const {
    // The bars before the first one that the rows make have come already (feed_earlier_official_bars).
    if (cursor.lower_array || cursor.slot_open == std::numeric_limits<std::int64_t>::min()) return;
    for (const Bar& bar : bars_without_rows(cursor.aggregator, cursor.timeframe, cursor.slot_open, from))
        publish(bar, true);
}

void source::PineStrategyHost::publish_request_bars(
        const PineRuntimeSecurityCursor& cursor, const AggregatedBar& result, std::int64_t row_ms,
        const PineRuntimeSecurityCursor::Delivery& publish) const {
    const auto& request = cursor.aggregator;
    const bool opens = request.first_input_ms() == row_ms;
    const bool own = result.is_complete && opens && result.bar.timestamp == request.current().timestamp;
    if (result.earlier_completion) publish(result.earlier_completion->bar, true);
    if (result.is_complete && !own) publish(result.bar, true);
    // An early row opens none. But the days in front of it are over by then.
    if (!cursor.lookahead_on
        && (opens || (takes_regular_hours(cursor.period_) && !request.has_pending_bucket())))
        feed_bars_without_rows(cursor, row_ms, publish);
    if (own) publish(result.bar, true);
}

void source::PineStrategyHost::publish_lower_tf_arrays() {
    for (auto& state : security_eval_states_) {
        auto& pine = pine_security_state(state.sec_id);
        if (!pine.lower_tf_array_requested || pine.finer_feed_served) continue;
        if (!pine.lower_tf_use_input && !scheduler_uses_aux_security_feed()) continue;
        auto& rows = pine.lower_tf_input_buffer;
        // The chart's own candle is authoritative even with a sparse
        // auxiliary feed or a last session shorter than the usual bar.
        if (pine.takes_chart_bar()) rows.push_back(*scheduler_.current_script_bar());
        const auto consumed = publish_lower_tf_rows(state, pine, rows);
        rows.erase(rows.begin(), rows.begin() + static_cast<std::ptrdiff_t>(consumed));
    }
}

std::size_t source::PineStrategyHost::publish_lower_tf_rows(
        SecurityEvalState& state, PineSecurityEvalState& pine,
        const std::vector<Bar>& rows, std::optional<std::int64_t> before_chart) {
    return publish_lower_tf_range(state, pine, rows, before_chart);
}

void source::PineStrategyHost::pass_rows_before_chart(SecurityEvalState& state, std::int64_t known) {
    auto& pine = pine_security_state(state.sec_id);
    auto& rows = pine.lower_tf_input_buffer;
    const auto consumed = publish_lower_tf_rows(state, pine, rows, known);
    rows.erase(rows.begin(), rows.begin() + static_cast<std::ptrdiff_t>(consumed));
}

template<class Rows>
std::size_t source::PineStrategyHost::publish_lower_tf_range(
        SecurityEvalState& state, PineSecurityEvalState& pine, const Rows& rows,
        std::optional<std::int64_t> before_chart) {
    const bool publish = !before_chart;
    const auto trading_days = scoped_trading_days(true);
    internal::AmbientEmaSeedingScope warmup(
        NativeExecutionConsumer::bound(*this).pump_ambient(), true);
    const detail::RequestedDayPartitionScope chart_day(
        NativeExecutionConsumer::bound(*this).pump_ambient(), chart_day_partition_,
        foreign_context_ == nullptr);
    pine.lower_tf_sub_bar_index = publish ? 0 : -1;
    const auto count = static_cast<std::size_t>(pine.lower_tf_input_aggregation_ratio);
    const bool calendar = count > 1 && state.aggregator.calendar_period() != CalendarPeriod::NONE;
    // The hours are asked once for all children up to their next edge.
    auto& kept = request_inputs(state).periods;
    if (count > 1) kept.under(internal::TradingCalendarScope::mark(symbol_calendar_));
    // Each child belongs to the interval
    // (open, close] containing its close. The final traded millisecond
    // locates that interval on the session clock.
    const auto input_close = [&](const Bar& child) {
        using Days = internal::TradingCalendarScope;
        const auto ms = child.timestamp;
        if (kept.input.holds(ms)) return kept.input.at(ms).close;
        const auto& tf = state.evaluator_input_tf;
        const auto& tz = syminfo_.timezone;
        const auto& session = syminfo_.session;
        const auto seconds = internal::tf_to_clock_seconds(tf);
        if (seconds <= 0 || seconds >= kSecPerDay) return timeframe_time_close(ms, tf, "", "", tf, tz, session);
        // A listed day has bars of its own, and the usual hours answer up to the next one. They also
        // answer for what trades beside the hours of a single date, for each child by itself.
        if (const auto listed = Days::listed_bar(ms, tf, tz, session, &kept.input)) return listed->close;
        const auto own = Days::corrected_day(ms, tz, session);
        const auto until = symbol_calendar_.empty() && !own ? Days::unchanged_until(ms, tz, session) : ms;
        const Days usual(nullptr, nullptr, nullptr);
        auto close = session_intraday_bucket_end_ms(ms, seconds, tz, session, kept.input);
        kept.input.until = std::min(kept.input.until, until);
        close = end_of_bar(ms, close, tf);
        // An early bar goes on up to the opening of such a date at most.
        return own && own->bounds.open > ms ? std::min(close, own->bounds.open) : close;
    };
    // The aggregator opens several months on their first date, time() with the first session of
    // theirs that takes place.
    const bool several_months = state.aggregator.calendar_period() == CalendarPeriod::MONTH
        && tf_multiplier(state.tf) > 1;
    // It doesn't know the list of all trading days. A day there can open at another time than the
    // hours do, and its bars count from that one, as for every other request (RequestCut).
    const auto* const dates = count > 1 && !calendar ? trading_dates() : nullptr;
    const auto requested = dates && !dates->empty() ? native_calendar::parse_timeframe(state.tf) : std::nullopt;
    const auto listed_bar = [&](std::int64_t ms, internal::BarGrid* grid = nullptr) {
        const auto* day = requested ? kept.day_of(*dates, ms) : nullptr;
        return day ? dated_period(*dates, *day, ms, *requested, syminfo_.timezone, syminfo_.session, grid)
                   : std::nullopt;
    };
    const auto bucket = [&](const Bar& child) {
        const auto close = input_close(child);
        const auto last = is_na(close) ? child.timestamp : close - 1;
        if (several_months)
            return timeframe_time(last, state.tf, "", "", state.tf, syminfo_.timezone, syminfo_.session);
        if (kept.target.holds(last)) return kept.target.at(last).open;
        const auto listed = listed_bar(last, &kept.target);
        return listed ? listed->open : state.aggregator.bucket_open_ms(last, kept.target);
    };
    // Whether the requested bar that opens at `open` with this row is over. A chart bar has the
    // ones that end in it.
    const auto over = [&](const Bar& first, std::int64_t open) {
        auto known = before_chart;
        if (publish) {
            known = chart_bar_known_until(scheduler_.current_script_bar()->timestamp);
            if (known) known = chart_inputs_end(*known);
            // A chart bar can hold rows from behind its close, as a week does those of a weekend
            // date. They are all there once history has a row of the next chart bar.
            if (const auto last = rows.back().timestamp; known && last >= *known) {
                const auto chart = NativeExecutionConsumer::bound(*this).script_calendar_interval(last);
                known = chart && history_row_from(state.aggregator, chart->next_period_open_ms)
                    ? chart->next_period_open_ms : input_close(rows.back());
            }
        }
        if (!known) return false;
        const auto &tz = syminfo_.timezone, &session = syminfo_.session;
        const auto at = calendar ? first.timestamp : open;
        // A day goes by the time of its first row. pine_time_close would read that as the stamp of a
        // chart bar (dated_instant), and a Sunday's row beside a chart of weeks as Monday's.
        const bool one_day = state.aggregator.calendar_period() == CalendarPeriod::DAY && tf_multiplier(state.tf) == 1;
        const auto close = one_day ? timeframe_time_close(at, state.tf, "", "", state.tf, tz, session)
                                   : own_close(at, state.tf);
        const auto* next = history_row_from(state.aggregator, *known);
        // The day can stop trading before the hours say so. The next row that history holds shows
        // it, for an element as for a value (aggregate_request_input).
        if (end_of_bar(at, close, state.tf) > *known)
            return next && !calendar && !requests_wait_for_close()
                && crosses_boundary(rows.back().timestamp, next->timestamp, CalendarPeriod::DAY, tz, session);
        // None is while history holds a later row of it (request_ends_without_row).
        return !next || bucket(*next) != open;
    };
    // In a chart bar of a day or less no row lies behind the close where its first and its last
    // one open in the hours. A longer one has several closes.
    const auto in_hours = [&](std::int64_t ms) {
        return trading_days.holds_chart_open(ms, syminfo_.timezone, syminfo_.session)
            && !trading_days.closing_print(ms, syminfo_.timezone, syminfo_.session);
    };
    const bool late = publish && !rows.empty()
        && (script_tf_seconds_ <= 0 || script_tf_seconds_ > kSecPerDay
            || !in_hours(rows.front().timestamp) || !in_hours(rows.back().timestamp));
    // Beside a second feed the chart's bars came with their own stamps. Else the run joins them.
    const auto chart_open = late && scheduler_uses_aux_security_feed()
        ? scheduler_.current_script_bar()->timestamp : pine.chart_row_ms;
    const std::function<std::optional<std::int64_t>(std::int64_t)> row_from
        = [&](std::int64_t at) -> std::optional<std::int64_t> {
        const auto row = std::lower_bound(rows.begin(), rows.end(), at,
            [](const Bar& bar, std::int64_t ms) { return bar.timestamp < ms; });
        if (row == rows.end()) return std::nullopt;
        return row->timestamp;
    };
    const bool whole_days = late && tf_is_daily_or_higher(script_tf_);
    // A row behind an early close that no bar of this length has (late_request_bar).
    const int late_seconds = late && count > 1 && !calendar && has_late_rows()
        ? internal::tf_to_clock_seconds(state.tf) : 0;
    const auto left_out = [&](const Bar& row) {
        const auto its = late_seconds > 0 ? late_request_bar(state.tf, late_seconds, row.timestamp) : std::nullopt;
        return its && !its->takes(row.timestamp);
    };
    // All elements of the batch share a caller, and one row of the table takes their numbers
    // one after the other. A callback can move that row: then it is looked for again.
    std::optional<PineRequestDeliveryScope> scope;
    const int sec_id = state.sec_id;
    const auto phase = static_cast<std::int64_t>(detail::run_phase(*this));
    RequestCallerIds::Place place;
    const int* batch_index = &pine.lower_tf_sub_bar_index;
#ifndef NDEBUG
    if (detail::force_lower_tf_index_lookup_for_test) batch_index = nullptr;
    const bool keeps_place = !detail::force_static_delivery_setter_for_test;
#else
    constexpr bool keeps_place = true;
#endif
    PineRequestDelivery delivery;
    delivery.publication = delivery.publication_present = delivery.actual_complete = true;
    auto consumed = rows.size();
    std::optional<std::size_t> waiting;  // the place of the first row that waits for the next chart bar
    std::optional<std::int64_t> following;  // the opening of the next requested bar
    for (auto it = rows.begin(); it != rows.end();) {
        const auto first = static_cast<std::size_t>(it - rows.begin());
        Bar bar = *it++;
        if (left_out(bar)) continue;
        const auto open = count <= 1 ? bar.timestamp : following ? *following : bucket(bar);
        // One behind the day's close only moves the expression's history on.
        const bool shown = publish && !(late && behind_days_close(state.tf, open, chart_open, row_from));
        std::size_t grouped = 1;
        if (count > 1) {
            // However many rows a requested bar has, it is one element. The hours can cut it
            // short, and a row is missing where nothing was traded.
            for (following.reset(); it != rows.end(); ++it) {
                if (left_out(*it)) continue;
                const auto at = bucket(*it);
                if (at != open) {
                    following = at;
                    break;
                }
                bar.high = std::max(bar.high, it->high);
                bar.low = std::min(bar.low, it->low);
                bar.close = it->close;
                bar.volume += it->volume;
                ++grouped;
            }
            // Only the last one can wait, with all of its rows, until its time is over. In a
            // chart bar one within the day has no more to come when it has all of them, nor
            // has one that isn't shown or, in a chart of whole days, lies outside the hours.
            const bool whole = publish && !calendar && (grouped >= count || !shown
                                                        || (whole_days && !in_hours(open)));
            if (it == rows.end() && !whole && !over(bar, open)) {
                consumed = first;
                break;
            }
            // The hours date a bar whose first row is missing.
            if (bar.timestamp > open && state.aggregator.input_seconds() < kSecPerDay)
                bar.timestamp = listed_bar(bar.timestamp) ? open : state.aggregator.bar_label_ms(bar.timestamp);
        }
        // A script puts whatever comes behind the first element into its array. So one that isn't
        // shown comes before the first one of the next chart bar, and none does when this chart
        // bar, of several days, goes on behind it.
        if (publish && !shown && pine.lower_tf_sub_bar_index > 0) {
            if (!waiting) waiting = first;
            continue;
        }
        waiting.reset();
        // A week or a month begins with its first session, as for every other request.
        const bool excluded = calendar
            ? request_input_excluded(state.tf, bar.timestamp, &state.aggregator, false, state.feed_count != 0)
            : outside_request_data(open);
        if (excluded || open < pine.first_bar_ms || behind_last_bars(open, pine.first_bar_ms)) continue;
        ++state.feed_count;
        state.current_sub_bar_count = static_cast<int>(grouped);
        const auto slot = state.eval_complete_count++;
        if (!shown || state.sec_id != sec_id) {
            scope.reset();
            place = {};
            dispatch_pine_request(state, bar, shown, slot, true);
        } else {
            delivery.requested_slot = slot;
            delivery.caller = request_active_caller_;
            delivery.caller_valid = delivery.caller != 0;
            if (!scope) {
                scope.emplace(*this, sec_id, delivery, bar.timestamp);
                request_delivery_stack_.back().synthesized_index = batch_index;
            } else {
                auto& frame = request_delivery_stack_.back();
                if (delivery.caller_valid && request_caller_ids_.turn(place, slot, request_next_caller_)) {
                    frame.body_caller = request_next_caller_++;
                    frame.delivery = delivery;
                    frame.body_open_ms = bar.timestamp;
                } else {
                    set_static_request_delivery(frame, sec_id, delivery, bar.timestamp);
                    frame.synthesized_index = batch_index;
                    place = {};
                }
                note_requested_bar(frame);
            }
            if (keeps_place && !place.generation && delivery.caller_valid)
                place = request_caller_ids_.place({5, sec_id, slot, phase});
            dispatch_requested_slot(state, pine, bar, bar.timestamp);
            pine.last_request_delivery = delivery;
        }
        if (shown) ++pine.lower_tf_sub_bar_index;
    }
    if (publish && pine.lower_tf_sub_bar_index == 0) clear_security(state.sec_id);
    return waiting ? std::min(consumed, *waiting) : consumed;
}

#ifndef NDEBUG
thread_local std::uint64_t source::detail::request_steps_for_test = 0;
#endif

// The chart day partition holds while a request of the chart's own symbol is cut, fed and
// completed only when the chart's own bars date it (no "D" feed) or the session is night
// window first.
bool source::PineStrategyHost::chart_dates_requests(
        const internal::TradingCalendarScope& trading_days, int64_t ms) const {
    return !foreign_context_ && (!trading_days.daily_feed()
        || session_grid_policy::night_leg_first(chart_day_partition_.session, chart_day_partition_.tz, ms));
}

// The script reads the chart's days while it runs, and a request that it makes is put together then.
// For the bars of such a request within the day the rule above holds all the same.
bool source::PineStrategyHost::leaves_out_chart_days(
        const TimeframeAggregator& requested, int64_t ms) const {
    return !native_security_feeds_.empty() && !foreign_context_ && active_native_day_partition()
        && requested.calendar_period() == CalendarPeriod::NONE
        && !chart_dates_requests(scoped_trading_days(), ms);
}

void source::PineStrategyHost::pine_feed_security_eval_state(
        SecurityEvalState& state, const Bar& input_bar,
        bool calling_bar_complete, std::optional<int64_t> next_ms,
        std::optional<int64_t> close_ms, bool input_runs) {
#ifndef NDEBUG
    ++detail::request_steps_for_test;
#endif
    const bool in_days = state.aggregator.calendar_period() != CalendarPeriod::NONE;
    // The trading dates for the request come from its own symbol.
    const auto trading_days = scoped_trading_days(in_days);
    auto& run = NativeExecutionConsumer::bound(*this);
    const detail::RequestedDayPartitionScope chart_days(
        run.pump_ambient(), chart_day_partition_,
        chart_dates_requests(trading_days, input_bar.timestamp));
    auto& request = request_inputs(state);
    PineSecurityEvalState& pine = request.site ? *request.site : pine_security_state(state.sec_id);
    // No bar of the requested timeframe is loaded (no_loaded_bars): the
    // site is never evaluated, so it and its TA read na throughout. An
    // array gets no row, so every chart bar publishes it empty.
    // A bound site takes its rows at the chart callback, independently
    // of the first or last available input bar.
    if (pine.no_loaded_bars || pine.uses_native_intrabar_feed() || pine.takes_chart_bar()) return;
    // The day of a live run can still wait for the print at its close. That one comes next then.
    if (in_days) {
        if (const auto print = print_behind(input_bar.timestamp)) next_ms = print;
    }
    using Rest = RequestInputs::Rest;
    request.site = &pine;
    request.stepped = false;
    request.rest = Rest::ask;
    request.rest_until = std::numeric_limits<int64_t>::max();
    // Up to when the hours hold every bar of the chart, or every row of a finer feed beside it, where the
    // request asks that.
    int64_t open_until = std::numeric_limits<int64_t>::max();
    const bool chart_input = request.by_chart_bars || (!scheduler_uses_aux_security_feed()
        && !NativeExecutionConsumer::bound(*this).joins_input());
    // Behind the end of a requested bar on a date that ends early (aggregate_request_input).
    const auto late = [&] {
        return !NativeExecutionConsumer::bound(*this).chart_bar_counts(
            state.aggregator, input_bar.timestamp, syminfo_.timezone, syminfo_.session);
    };
    // On a chart within the day an early or a late bar is in no day, week or month, but in the evening of a
    // date that has nothing inside its hours.
    if (in_days && script_tf_seconds_ > 0 && script_tf_seconds_ < kSecPerDay) {
        const auto held = [&](int64_t at) {
            return internal::TradingCalendarScope::takes_bar(state.aggregator, at, script_tf_seconds_,
                syminfo_.timezone, syminfo_.session, state.aggregator.holds_every_date());
        };
        const bool counts = close_ms ? held(*close_ms - static_cast<int64_t>(script_tf_seconds_) * 1000)
                                     : !chart_input || held(input_bar.timestamp);
        if (!counts && !late()) {
            request.periods.merges = {};
            // The close of the chart bar answers for all of its bars.
            if (close_ms) request.rest = Rest::nothing;
            clear_gapped_request(state, pine);
            return;
        }
        if (chart_input || close_ms)
            open_until = internal::TradingCalendarScope::chart_open_until(
                input_bar.timestamp, syminfo_.timezone, syminfo_.session);
    }
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    // A site the second auxiliary feed serves takes that feed's bars only.
    if (pine.finer_feed_served && !aux_security_finer_feeding_) return;
#endif
    if (pine.lower_tf_array_requested) {
        pine.lower_tf_input_buffer.push_back(input_bar);
        request.rest = Rest::collect;
        return;
    }
    // Most inputs only merge. The last whole step said how far that goes, and
    // it stands as long as the calendar can't answer otherwise.
    request.periods.under(internal::TradingCalendarScope::mark(symbol_calendar_));
    request.stepped = request.periods.mark.generation != 0;
    if (merge_request_input(state, request, input_bar, calling_bar_complete, next_ms)) return;
    // The next row that counts tells whether a day, a week or a month goes on.
    if (in_days) next_ms = next_request_row(state.aggregator, state.tf, input_bar.timestamp, next_ms);
    // Another step can still go on with the merge alone in place of its questions.
    const bool joins = joins_bucket(state, request, input_bar, next_ms);
    const auto merges = std::exchange(request.periods.merges, {});
    // Load earlier native rows only before the first input or delivery.
    // Empty slices can already have published rows before the feed starts.
    const auto native = static_cast<std::size_t>(state.native_feed_index);
    const auto has_own_rows = [&] {
        return native < native_security_feeds_.size()
            && internal::native_feed_period(native_security_feeds_[native].tf)
                == internal::native_feed_period(state.tf);
    };
    if (!state.feed_count && !state.eval_complete_count
        && input_bar.timestamp > security_data_start_ms_ && has_own_rows()) {
        feed_native_request_rows(state, pine, native_security_feeds_[native].rows(),
                                 state.aggregator.bucket_open_ms(input_bar.timestamp), false);
        // With gaps on the first chart bar shows no bar that ended before it.
        if (!pine.lookahead_on) begin_request_chart_bar(state, pine.chart_row_ms);
        // read_request_periods goes on behind them.
        if (state.feed_count && reads_request_periods(state.tf, pine.lookahead_on))
            state.fixed_clock.cursor_ms = pine.last_published_label;
    }
    // Arrays are filtered at the opens of the assembled rows.
    // Scalars must be filtered before their aggregators see any input.
    // Once the request has begun, none of its data is left out (request_input_excluded).
    const bool in_its_data = state.feed_count != 0 && !outside_request_data(input_bar.timestamp)
        && !scheduler_.before_last_bars();
    if (!in_its_data && request_input_excluded(state, input_bar.timestamp, request.periods.excluded)) {
        // So are the next ones in the same stretch, where nothing else waits for them. One that
        // waits for the script's first bar has no stretch: each of them is asked for.
        if (request.periods.excluded.holds(input_bar.timestamp)
            && !has_own_rows() && !pine.calling_open_latches_first) {
            request.rest = Rest::nothing;
            request.rest_until = request.periods.excluded.until;
        }
        return;
    }
    // A requested EMA waits for a full window even when the timeframe changes per bar.
    internal::AmbientEmaSeedingScope _na_warmup_scope(run.pump_ambient(), true);

    const auto unit = state.aggregator.calendar_period();
    const bool regular = takes_regular_hours(unit)
        || (pine.lookahead_on && shown_by_stamp(unit, pine.chart_row_ms));
    const auto chart_ms = regular ? chart_opening(state) : pine.chart_row_ms;
    // One step to the period that the chart bar reads, the one that holds its first
    // row. Only a forming last input moves the value within a chart bar.
    const auto next_projection = [&] {
        auto& held = pine.historical_projections;
        if (held.size() < 2 || held[1].first_child_ms
                > (held.front().is_complete ? chart_ms : input_bar.timestamp)) return false;
        // No reader asks for an ended period: [n] reads the request's own history.
        held.erase(held.begin());
        read_projected_periods(state, pine, false);
        ++pine.historical_projection_cursor;
        pine.historical_projection_dispatched = false;
        return true;
    };
    if (pine_native_fixed_security_clock(state)) {
        const auto& consumer = NativeExecutionConsumer::bound(*this);
        const Bar* calling = nullptr;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
        if (aux_security_feed_enabled()) calling = scheduler_.current_script_bar();
#endif
        const bool before_chart = calling && input_bar.timestamp < calling->timestamp;
        const auto chart = consumer.script_calendar_interval(
            calling && !before_chart ? calling->timestamp : input_bar.timestamp);
        if (!chart) return;
        pine_begin_native_fixed_chart(state, chart->open_ms);
        std::optional<native_calendar::NativeInterval> input;  // resolved by input_horizon()
        const auto input_horizon = [&] {
            if (calling) {
                const auto* calendar = native_calendar::kept_calendar(syminfo_.session, syminfo_.timezone);
                const auto& tf = state.aggregator.request_frames(state.tf, security_input_tf_).input;
                if (calendar && tf && syminfo_.session_corrections.empty()) {
                    input = native_calendar::interval_containing(*calendar, *tf, input_bar.timestamp);
                } else if (calendar && tf) {
                    native_calendar::SessionDayMemo memo;
                    memo.own_hours(*calendar, syminfo_.session_corrections);
                    input = native_calendar::interval_containing(*calendar, *tf, input_bar.timestamp, memo);
                }
            } else {
                input = consumer.accepted_input_interval(input_bar.timestamp);
            }
            if (!input) return input_bar.timestamp;
            auto horizon = std::min(std::min(input->last_traded_close_ms, input->next_period_open_ms),
                                    std::min(chart->last_traded_close_ms, chart->next_period_open_ms));
            if (next_ms && *next_ms > input_bar.timestamp)
                horizon = std::min(horizon, *next_ms);
            return horizon;
        };
        // A tick or an out-of-session input supplies no confirmed horizon.
        const auto horizon = input_horizon();
        if (!input || horizon <= input_bar.timestamp) return;
        Bar seat = input_bar;  // a label outside traded time is seated as the kernel clock seats it
        seat.timestamp = consumer.fixed_clock_seat(seat.timestamp, input->eligible_open_ms, horizon);
        if (!state.fixed_clock.cursor_ms && seat.timestamp >= horizon) return;  // starts no clock
        if (!state.fixed_clock.cursor_ms) state.fixed_clock.cursor_ms = seat.timestamp;
        pine_drain_native_fixed_security(state, seat.timestamp, seat.timestamp);
        if (seat.timestamp >= horizon) return;  // no traded time before the horizon: not observed
        state.aggregator.observe_fixed(state.fixed_clock, seat);
        ++state.feed_count;
        // This input and its accepted successor say whether it was its
        // session-day's last: the early-close context of the bucket it leaves open.
        pine_drain_native_fixed_security(
            state, horizon, seat.timestamp, next_ms);
        return;
    }

    if (reads_request_periods(state, request)) {
        auto stamp = input_bar.timestamp;
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
        if (aux_security_feed_enabled()) {
            // The first chart bar also reads the rows before it. The official bars
            // before all of them have been read above, and only once.
            const Bar* calling = scheduler_.current_script_bar();
            if (!calling || stamp < calling->timestamp) {
                ++state.feed_count;
                return;
            }
            stamp = calling->timestamp;
        }
#endif
        const auto chart = chart_bar_inputs(stamp);
        if (!chart || pine.native_gap_chart_open == chart->open_ms) return;
        pine_begin_native_fixed_chart(state, chart->open_ms);
        const auto rows = read_request_periods(state.aggregator, state.sec_id, state.tf, pine.lookahead_on,
                                               pine.next_row, state.fixed_clock.cursor_ms, stamp, *chart,
                                               [&](const AggregatedBar& period) {
            if (state.native_feed_index >= 0 && native_security_feeds_changed_)
                throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                    "native security feeds changed during the run");
            Bar bar = period.bar;
            // The next chart bar reads on from here, also behind a bar that is left out.
            state.fixed_clock.cursor_ms = bar.timestamp;
            state.current_sub_bar_count = period.sub_bar_count;
            // The official prices of a forming period are not known yet.
            if (period.is_complete || !historical_tail_enabled())
                substitute_native_security_bar(state, bar, /*count_miss=*/period.is_complete);
            if (!period.is_complete) {
                dispatch_partial_request(state, bar);
                return;
            }
            pine.apply_heikin_ashi(bar, true);
            ++state.eval_complete_count;
            pine.last_published_label = bar.timestamp;
            dispatch_pine_request(state, bar, true, state.eval_complete_count - 1, true);
        });
        state.feed_count += static_cast<std::int64_t>(rows);
        // The chart bar's first row has read them all.
        if (state.feed_count) {
            request.rest = Rest::nothing;
            request.rest_until = chart->next_period_open_ms;
        }
        return;
    }

    // A longer period is read to its end on the first chart bar that opens in it.
    // History before the first such period runs on the request's own clock.
    const auto& ahead = pine.historical_projections;
    const bool begun = !ahead.empty() && (regular ? chart_ms : input_bar.timestamp) >= ahead.first_child_ms;
    // The run's first period can open inside a chart bar, too. In a live run its rows have waited
    // for the next one (feed_request_row).
    const bool read_ahead = begun && (scheduler_.retains_stream() || chart_ms >= ahead.first_child_ms);
    const auto read_final = [&] {
        state.feed_count++;
        if (pine.historical_projection_dispatched && !next_projection()) {
            // gaps_off holds the last dispatch until the next entry. No callback
            // here: histories keep the slot opened on that period's first
            // retained child.
            ++state.current_sub_bar_count;
            return;
        }
        // A period in which no chart bar opens still counts in requested history.
        do {
            pine.historical_projection_dispatched = true;
            const auto& projection = pine.historical_projections.front();
            const bool complete = projection.is_complete;
            Bar projected_bar = projection.bar;
            // On history the exchange bar wins even if the chart ends partway through its
            // period. On a forming tail and in a live run its final print is not yet
            // observable, including on the confirmed children of that period. A missing
            // partial is not a native miss.
            if (complete || !(historical_tail_enabled() || scheduler_.retains_stream()))
                substitute_native_security_bar(state, projected_bar, /*count_miss=*/complete);
            pine.apply_heikin_ashi(projected_bar, complete);
            // Count only inputs seen so far, even when projecting the final price.
            if (state.current_sub_bar_count > 0 && !same_requested_bucket(state, projected_bar))
                state.current_sub_bar_count = 0;
            ++state.current_sub_bar_count;
            const auto slot = state.eval_complete_count;
            if (complete) {
                state.eval_complete_count++;
            } else {
                state.eval_partial_count++;
            }
            dispatch_pine_request(state, projected_bar, complete, slot, complete);
        } while (next_projection());
    };
    // The live bars of a run go on from those of its warmup, so the aggregator takes these too.
    if (read_ahead && !scheduler_.retains_stream()) {
        read_final();
        // Up to the next period the later inputs are only counted.
        const auto& held = pine.historical_projections;
        if (!outside_request_data(input_bar.timestamp)) request.rest = Rest::count;
        request.rest_until = held.size() > 1 ? std::min(open_until, held[1].first_child_ms) : open_until;
        return;
    }
    // Such a first period, or the run's first regular hours, shows from the next chart bar on. The
    // bars before these hours do nothing. But until the first input each can be behind another
    // official bar.
    if ((begun || (regular && !ahead.empty())) && !scheduler_.retains_stream()) {
        if (!begun && (state.feed_count || !has_own_rows())) {
            request.rest = Rest::nothing;
            request.rest_until = ahead.first_child_ms;
        }
        return;
    }

    const std::string& feed_tf = request.by_chart_bars ? script_tf_
        : security_input_tf_.empty() ? input_tf_ : security_input_tf_;
    // A request in days has returned above when the hours do not hold its chart bar.
    const bool open_is_held = close_ms || chart_input;
    Bar taken = input_bar;
    // The regular hours, late rows and the exchange's own bars are asked only where they can say something.
    const auto outside = in_days ? beside_regular_hours(state.aggregator, taken, feed_tf, state.tf,
                                                        pine.lookahead_on ? -1 : state.sec_id) : std::nullopt;
    AggregatedBar ab = joins
        ? AggregatedBar{state.aggregator.merge(taken), false, state.aggregator.merged_bars(), false,
                        std::nullopt, merges}
        : outside ? *outside
        : take_request_input(state.aggregator, taken, feed_tf, state.tf, pine.lookahead_on,
            next_ms, close_ms, !pine.lookahead_on, symbol_calendar_, syminfo_.timezone, syminfo_.session,
            open_is_held, &request.periods);
    ab.merges.until = std::min(ab.merges.until, open_until);
    if (in_days) ab.merges = within_regular_hours(ab.merges, unit, input_bar.timestamp, feed_tf);
    if (!pine.lookahead_on)
        run.note_late_end(*this, state.sec_id, state.tf, state.aggregator, ab, input_bar.timestamp);
    // A day whose chart bar is looked up by the input needs the whole step for each of
    // them. One whose close is looked up is judged there; with lookahead none is.
    if ((open_is_held || state.aggregator.calendar_period() != CalendarPeriod::DAY)
        && (pine.lookahead_on || state.aggregator.target_seconds() != kSecPerDay
            || request.periods.target.holds(input_bar.timestamp)))
        request.periods.merges = ab.merges;
    const auto late_bar = ahead_of_early_close(input_bar.timestamp) ? std::nullopt
        : late_request_bar(state.aggregator, state.tf, input_bar.timestamp, pine.lookahead_on);
    const bool has_own_bars = state.native_feed_index >= 0 && !pine.lookahead_on;
    // An input of a chart bar that is left out ends nothing. But the days that the exchange has in front of an
    // early bar are over by then.
    if (!ab.sub_bar_count) {
        if (outside && !pine.lookahead_on && !state.aggregator.has_pending_bucket())
            feed_bars_without_rows(state, pine, input_bar.timestamp);
        clear_gapped_request(state, pine);
        // Before the requested bar opens the next ones beside the regular hours do nothing either. But
        // the next chart bar still takes away what this one has brought, and until the first input
        // each of them can be behind another official bar.
        if (outside && !brought_by_chart_bar(pine) && (state.feed_count || !has_own_rows())) {
            request.rest = Rest::nothing;
            request.rest_until = within_regular_hours({std::numeric_limits<int64_t>::max()},
                state.aggregator.calendar_period(), input_bar.timestamp, feed_tf).until;
        }
        return;
    }
    // Behind the close of a date that ends early few rows come. One of them can open a
    // requested bar and end it.
    const auto beside = [&] {
        return trading_days.passed_close(input_bar.timestamp, syminfo_.timezone, syminfo_.session).has_value();
    };
    if (ab.current_reached_end && state.evaluator_input_tf == feed_tf && (chart_input || beside())) {
        ab = state.aggregator.complete_boundary_input(ab);
    }
    if (read_ahead) {
        if (!pine.first_bucket_published) return read_final();
        // It was held back until the script had run. The next chart bar reads its period.
        ++state.feed_count;
        return;
    }
    // The warmup of a live run can have read a period to its end that none of its inputs
    // ended here. The live input behind it then only opens the next period.
    const auto already_read = [&](const Bar& bar) {
        return pine.lookahead_on && state.aggregator.is_active()
            && pine.last_request_delivery.actual_complete && same_requested_bucket(state, bar);
    };
    if (ab.earlier_completion && already_read(ab.earlier_completion->bar)) ab.earlier_completion.reset();
    if (ab.is_complete && already_read(ab.bar)) ab = {state.aggregator.current(), false, 1};
    // Behind the end that the hours give a bar more inputs can come for it, as those of a
    // Saturday for its week. The bar goes on in its place, with its Heikin-Ashi opening.
    if (!ab.is_complete && already_read(ab.bar)) {
        // Over history one with the exchange's prices has its final ones by then, and no later row changes them.
        if (state.native_feed_index >= 0 && !historical_tail_enabled() && !scheduler_.retains_stream()) {
            request.periods.merges = {};
            ++state.feed_count;
            return;
        }
        state.eval_complete_count = pine.last_request_delivery.requested_slot;
        pine.ha_prev_close = pine.ha_prev_open;
    }
    // The hours can also have ended one there that was read as still running. No later input
    // says so again, and the one that opens the next period counts it, as it was shown last.
    if (scheduler_.retains_stream() && pine.last_request_delivery.requested_slot == state.eval_complete_count
        && !same_requested_bucket(state, ab.earlier_completion ? ab.earlier_completion->bar : ab.bar)) {
        ++state.eval_complete_count;
        if (pine.ha_seeded) {
            pine.ha_prev_open = (pine.ha_prev_open + pine.ha_prev_close) / 2;
            pine.ha_prev_close = state.latest_close;
        }
    }
    // A request fed here can still have a partial bar when its session ends.
    if (!ab.is_complete && !pine.lookahead_on && state.aggregator.has_pending_partial()
        && state.aggregator.target_seconds() == kSecPerDay && !symbol_calendar_day(input_bar.timestamp)) {
        const int input_seconds = internal::tf_to_clock_seconds(feed_tf);
        internal::FeedCalendar clock;
        int64_t same_day = 0;  // until when the inputs have this session day
        const auto session_open = internal::period_open_until(
            input_bar.timestamp, syminfo_.timezone, syminfo_.session,
            CalendarPeriod::DAY, clock, same_day);
        const bool next_session = state.aggregator.early_close_completes()
            && next_ms && *next_ms > input_bar.timestamp
            && session_period_open_ms(*next_ms, syminfo_.timezone,
                                      syminfo_.session, CalendarPeriod::DAY)
                != session_open;
        const auto session_close = session_period_close_ms(
            input_bar.timestamp, syminfo_.timezone, syminfo_.session,
            CalendarPeriod::DAY);
        const bool reaches_close = input_seconds > 0
            && input_bar.timestamp + static_cast<int64_t>(input_seconds) * 1000
                >= session_close;
        // A date can trade behind its close alone. That evening is one bar, up to its last row.
        const bool evening = next_ms && input_bar.timestamp >= session_close
            && state.aggregator.bucket_open_ms(*next_ms) == state.aggregator.bucket_open_ms(input_bar.timestamp);
        // The chart bar can go on behind the close of a date that ends early. The day doesn't.
        const bool goes_on = next_ms && !late_request_row(state.aggregator, state.tf, *next_ms)
            && (evening || trading_days.passed_close(*next_ms, syminfo_.timezone, syminfo_.session))
            && NativeExecutionConsumer::bound(*this).chart_bar_counts(
                state.aggregator, *next_ms, syminfo_.timezone, syminfo_.session);
        if (next_session || (reaches_close && !goes_on)) {
            ab = state.aggregator.complete_pending_partial();
        } else if (input_seconds > 0) {
            // A later input that stays short of this close doesn't end the cell either.
            const auto last = std::min(same_day, session_close) - input_seconds * int64_t{1000};
            request.periods.merges = ab.merges;
            request.periods.merges.until = std::min(ab.merges.until, last + 1);
        }
    }
    state.feed_count++;
    if (ab.earlier_completion) {
        auto& earlier = *ab.earlier_completion;
        substitute_native_security_bar(state, earlier.bar);
        take_chart_days(state, earlier.bar);
        pine.apply_heikin_ashi(earlier.bar, true);
        state.current_sub_bar_count = earlier.sub_bar_count;
        ++state.eval_complete_count;
        pine.last_published_label = earlier.bar.timestamp;
        dispatch_pine_request(state, earlier.bar, true, state.eval_complete_count - 1, true);
    }
    // The exchange can have bars in which the run has no row. They come in front of the one that this input opens,
    // and behind the one that it ends. `own`: the bar in hand is the one that it opens.
    const bool own = state.aggregator.first_input_ms() == input_bar.timestamp
        && ab.bar.timestamp == state.aggregator.current().timestamp;
    if (own && has_own_bars) feed_bars_without_rows(state, pine, input_bar.timestamp);
    state.current_sub_bar_count = ab.sub_bar_count;
    // The first requested bar of a chart bar can go on behind it. Where the last rows of the chart bar are
    // missing, as those of days off that nobody told, the next row says that it is over.
    const auto show_so_far = [&](const Bar& bar) {
        const auto over = [&] {
            if (calling_bar_complete || !next_ms) return calling_bar_complete;
            const auto chart = NativeExecutionConsumer::bound(*this).script_inputs(input_bar.timestamp);
            return chart && *next_ms >= chart->next_period_open_ms;
        };
        const bool first = pine.calling_open_latches_first && !pine.first_bucket_published
            && (script_tf_seconds_ <= 0 || script_tf_seconds_ > kSecPerDay);
        const auto whole = first && over()
            ? whole_bar_ahead(state.aggregator, state.tf, input_bar.timestamp) : std::nullopt;
        dispatch_partial_request(state, whole.value_or(bar));
    };
    if (input_runs && ab.is_complete && ab.bar.timestamp == state.aggregator.current().timestamp
        && (!late() || (late_bar && late_bar->takes(input_bar.timestamp)))) {
        // This input ends the requested bar, but its trades still come. Until
        // it is over (release_held_request_rows), the script sees the bar running.
        dispatch_partial_request(state, ab.bar, true);
    } else if (ab.is_complete) {
        // The aggregator decided WHEN the bucket completes; a native feed for
        // this timeframe decides WHAT it closed at (the settlement / official
        // print), before any Heikin-Ashi derivation. Partial (lookahead_on)
        // peeks keep the running aggregate.
        substitute_native_security_bar(state, ab.bar);
        take_chart_days(state, ab.bar);
        // A live run gives a bar of whole hours out at an early close and again with each later
        // row. It keeps its place in the request's history and its Heikin-Ashi opening.
        const bool again = late_bar && !pine.lookahead_on && state.eval_complete_count > 0
            && pine.last_published_label == ab.bar.timestamp;
        if (again) pine.ha_prev_close = pine.ha_prev_open;
        pine.apply_heikin_ashi(ab.bar, true);
        if (!again) state.eval_complete_count++;
        // An input bar can open a new bucket while the aggregator returns
        // the previous bucket. For example, the 21:54 bucket on Thanksgiving
        // holds only the 21:56 minute. It comes out when the 21:59 minute
        // opens the 21:57 bucket.
        //
        // Under lookahead_on, the first sub-bar of the previous bucket
        // already opened a history slot with compute. Finish that slot
        // with recompute. A second compute would add an extra bar and
        // shift later values such as RSI. The input bar that opened the
        // new bucket still needs its own slot. Open it here, just as the
        // merge branch below does for the first sub-bar.
        //
        // With lookahead_off there are no partial readings. Each completed
        // bucket gets a new history slot.
        //
        // Compare the returned bucket with the aggregator's current one.
        // At a boundary, feed_calendar_mode and feed_ratio_mode return the
        // previous bucket and leave the new one current. A bucket completed
        // by count, end time, session close or the last input of a calendar
        // period is still current.
        //
        // For a week or month, bar_label_ms(input) gives the day's stamp.
        // Using it here could count the same week twice on its last day.
        // A weekly calculation would then update its state twice and
        // compare the week's value with a copy of itself.
        const bool boundary_emission = pine.lookahead_on
            && state.aggregator.is_active()
            && ab.bar.timestamp != state.aggregator.current().timestamp;
        pine.last_published_label = ab.bar.timestamp;
        dispatch_pine_request(state, ab.bar, true, state.eval_complete_count - 1, true);
        if (!own && has_own_bars) feed_bars_without_rows(state, pine, input_bar.timestamp);
        if (boundary_emission) {
            state.current_sub_bar_count = 1;  // Only the input that opened the new bucket.
            show_so_far(state.aggregator.current());
        }
    } else if (pine.lookahead_on) {
        // Partial (in-progress) bucket: the index the completion will carry.
        show_so_far(ab.bar);
    } else {
        state.current_bar = ab.bar;
        clear_gapped_request(state, pine);
    }

    // The calling chart bar's last finer bar left the finer bucket it
    // opened (or merged into) partial: its count, real end and session
    // close all lie beyond the chart bar's last sub-bar (the Thanksgiving
    // 21:57 3m bucket holding the 21:59 minute alone; the 2-minute 20:57
    // bucket of a day whose 20:59 minute did not trade). As recorded on
    // TradingView, the chart bar's close reads that last bucket: the
    // 21:59 minute's RSI is 72.64, while the previous bucket reads 38.87.
    // Finalize it now unless it extends past the chart bar's end.
    // A dense feed whose final bucket completed on its
    // count has no pending partial and is untouched
    // (calling_close_completes_partial).
    if (calling_bar_complete && pine.calling_close_completes_partial && state.aggregator.has_pending_partial()) {
        // Outside the hours the chart's own bar lasts from its opening, not from this row.
        auto chart_open = input_bar.timestamp;
        if (scheduler_uses_aux_security_feed() && is_na(chart_bar_close_ms(chart_open)))
            chart_open = scheduler_.current_script_bar()->timestamp;
        if (request_bar_ended(state.aggregator, state.tf, chart_open)) finish_pending_request_bar(state);
    }
}


// ---- request.security of another symbol (lane XSYM-D) ----------------------
//
// A site of ANOTHER symbol reads that symbol's own bars, installed before the
// run (strategy_set_symbol_feed). They are merged into the chart by the chart
// bar's own time and close (merge_foreign_security_sites), whether the chart's
// bars came in as they are or are cut from finer ones: the payload is
// evaluated on each eligible bar in the requested context, by the barmerge
// flags and ignore_invalid_symbol.

namespace {

// The one timeframe spelling of the symbol-data stores, the requests
// manifest's: whole minutes as a bare integer ("15", "240"), days, weeks,
// months and seconds as <n>D|W|M|S, Pine's bare "D"/"W"/"M"/"S" folded to a
// count of one. Any other text is kept as it is, and no feed will match it.
std::string canonical_symbol_timeframe(const std::string& tf) {
    if (tf.size() == 1 && (tf[0] == 'D' || tf[0] == 'W' || tf[0] == 'M' || tf[0] == 'S'))
        return "1" + tf;
    return tf;
}

// First daily bar ending after the instant. Its open may be across a gap.
std::optional<SessionPeriod> daily_interval(const NativeInstrumentFeedReadView& feed,
                                             std::int64_t ms) {
    if (feed.close_count == 0) return std::nullopt;
    const auto* end = feed.close_ms + feed.close_count;
    const auto* close = std::upper_bound(feed.close_ms, end, ms);
    if (close == end) return std::nullopt;
    const auto open = feed.bars.data[close - feed.close_ms].timestamp;
    return SessionPeriod{open, *close};
}

// A served bar dates exactly the instants it covers. Keep the listed
// intervals on either side and in the gaps, including for earlier reads.
internal::TradingSessions trading_sessions(const internal::TradingSessions& listed,
                                            const NativeInstrumentFeedReadView& feed) {
    internal::TradingSessions days;
    auto at = std::numeric_limits<std::int64_t>::min();
    auto served = daily_interval(feed, at);
    const auto append_served = [&] {
        days.emplace_back(served->open, served->close);
        at = served->close;
        served = daily_interval(feed, at);
    };
    for (const auto& [open, close] : listed) {
        while (served && served->open < close) {
            const auto start = std::max(at, open);
            if (start < served->open) days.emplace_back(start, served->open);
            append_served();
        }
        const auto start = std::max(at, open);
        if (start < close) days.emplace_back(start, close);
    }
    while (served) append_served();
    return days;
}

bool parse_fact_number(const std::string& text, double& value) {
    if (text.empty()) return false;
    std::size_t used = 0;
    try {
        value = std::stod(text, &used);
    } catch (...) {
        return false;
    }
    return used == text.size();
}

// The doors install before a run: a run in progress (a stream's warmup or
// realtime leg included) has already staged and hashed what it reads.
constexpr const char* kRunInProgress =
    "a run is in progress; request data is installed before a run begins";

bool run_in_progress(const NativeStrategyHost& host) {
    return host.native_state().kind == NativeLifecycleKind::Running;
}

void warn_of_requested_hours(const BacktestEngine& host, const SymInfo& symbol) noexcept {
    if (symbol.session.find(',') == std::string::npos) return;
    try {
        const auto* hours = native_calendar::kept_calendar(symbol.session, symbol.timezone);
        if (!hours || !native_calendar::opens_both_evenings(*hours)) return;
        // Share the chart's key so the first such session speaks for the run.
        NativeExecutionConsumer::bound(host).record_live_run_warning(
            0, "session_days_not_named", [&](const auto& write) {
                std::string args = "{\"session\":";
                internal::canonical_json::append_json_string(args, symbol.session);
                args.push_back('}');
                write(args);
            });
    } catch (...) {
        NativeExecutionConsumer::mark_run_warnings_unavailable(const_cast<BacktestEngine&>(host));
    }
}

}  // namespace

void source::PineStrategyHost::register_security_eval(
        int sec_id, const std::string& symbol, const std::string& requested_tf,
        const char* input_tf, bool lookahead_on, bool gaps_on, bool ignore_invalid_symbol) {
    register_security_eval(sec_id, symbol, requested_tf, std::string(input_tf),
                           lookahead_on, gaps_on, ignore_invalid_symbol);
}

void source::PineStrategyHost::register_security_eval(
        int sec_id, const std::string& symbol, const std::string& requested_tf,
        const std::string& input_tf, bool lookahead_on, bool gaps_on,
        bool ignore_invalid_symbol) {
    // The evaluator input is the symbol's own feed, not the chart's: the
    // chart's input timeframe plays no part in the site.
    (void)input_tf;
    ForeignSecuritySite site;
    site.symbol = symbol;
    site.requested_tf = requested_tf;
    site.lookahead = lookahead_on;
    site.gaps = gaps_on;
    site.ignore_invalid = ignore_invalid_symbol;
    foreign_security_sites_[sec_id] = std::move(site);
}

std::int64_t source::PineStrategyHost::find_symbol_feed(const std::string& key,
                                                        const std::string& tf) const {
    for (std::size_t i = 0; i < symbol_feed_views_.size(); ++i) {
        const auto& feed = installed_symbol_feed(i);
        if (feed.instrument == key && feed.tf == tf)
            return static_cast<std::int64_t>(i);
    }
    return -1;
}

// AR-R4: an applied configure holds the feeds' bytes in the kernel's run spec
// (prepare_native_begin), which keeps them, in this host's order, from that
// configure to the next one: the spec is moved, never rewritten, from Ready to
// Running to Completed, and a failure carries it into Failed.
const std::vector<NativeInstrumentFeed>& source::PineStrategyHost::installed_symbol_feeds() const {
    if (!symbol_feeds_lent_) return symbol_feeds_;
    const NativeRunSpec* spec = detail::run_spec(*this);
    if (spec == nullptr || spec->instrument_feeds.size() != symbol_feed_views_.size())
        throw coded<std::logic_error>(
            RunFailureCode::engine_invariant, {},
            "request data: the run spec no longer holds the symbol feeds");
    return spec->instrument_feeds;
}

const NativeInstrumentFeed& source::PineStrategyHost::installed_symbol_feed(
        std::size_t i) const {
    return installed_symbol_feeds().at(i);
}

bool source::PineStrategyHost::visit_feed_names(const std::vector<NativeInstrumentFeed>& feeds,
                                                FeedNames& names, bool recording) {
    std::size_t at = 0;
    const auto byte = [&](char value) {
        if (recording) { names.push_back(value); return true; }
        return at < names.size() && names[at++] == value;
    };
    const auto length = [&](std::size_t value) {
        for (std::size_t i = 0; i < sizeof(value); ++i, value >>= 8)
            if (!byte(static_cast<char>(value & 255))) return false;
        return true;
    };
    const auto text = [&](const std::string& s) {
        if (!length(s.size())) return false;
        for (char ch : s) if (!byte(ch)) return false;
        return true;
    };
    for (const auto& feed : feeds) {
        if (!text(feed.instrument) || !text(feed.tf) || !length(feed.columns.size())) return false;
        for (const auto& column : feed.columns)
            if (!text(column.name)) return false;
    }
    return recording || at == names.size();
}

void source::PineStrategyHost::restore_symbol_feeds(std::int64_t replaced,
                                                   const BorrowedFeedSlot* view) {
    // Keep the previous run whole, but copy back only feeds the next run
    // will use. Finish all fallible work before handing over the directory.
    std::vector<NativeInstrumentFeed> restored;
    if (symbol_feeds_lent_) {
        const auto& feeds = installed_symbol_feeds();
        if (!lent_names_ || !visit_feed_names(feeds, *lent_names_, false))
            throw coded<std::logic_error>(RunFailureCode::engine_invariant, {},
                "request data: the run spec holds other symbol feeds");
        restored.resize(feeds.size());
        for (std::size_t i = 0; i < feeds.size(); ++i)
            if (i != static_cast<std::size_t>(replaced)) restored[i] = feeds[i];
    }
    if (replaced >= 0)
        symbol_feed_views_.set(static_cast<std::size_t>(replaced), view ? *view : BorrowedFeedSlot{});
    if (!symbol_feeds_lent_) return;
    symbol_feeds_.swap(restored);
    symbol_feeds_lent_ = false;
    lent_names_.reset();
}

// A door's restore: the reason it failed, empty when the store holds its
// bytes, so the door refuses with that text rather than with none.
std::string source::PineStrategyHost::restore_symbol_feeds_reason(
        std::int64_t replaced, const BorrowedFeedSlot* view) {
    try {
        restore_symbol_feeds(replaced, view);
    } catch (const std::exception& error) {
        return std::string("request data could not be restored: ") + error.what();
    }
    return {};
}

void source::PineStrategyHost::prepare_foreign_security_sites() {
    SymbolDates dates;
    for (auto& entry : foreign_security_sites_)
        open_foreign_security_site(entry.first, entry.second, dates);
}

void source::PineStrategyHost::open_foreign_security_site(
        int sec_id, ForeignSecuritySite& site, SymbolDates& dates) const {
    site.tf = canonical_symbol_timeframe(site.requested_tf.empty() ? script_tf_
                                                                   : site.requested_tf);
    site.invalid = false;
    site.feed = 0;
    site.delivered = 0;
    site.column_row = -1;
    site.close_ms = 0;
    site.days.reset();
    site.due_ms = std::numeric_limits<std::int64_t>::min();
    site.eval = SecurityEvalState{};
    site.eval.sec_id = sec_id;
    site.eval.tf = site.tf;
    const std::string key = request_symbol_key(site.symbol);  // the listing it names; two pro_name listings of its ticker refuse it
    const SymbolFacts* known = symbol_facts_.count(key) ? &symbol_facts_.at(key) : nullptr;
    site.facts = known;
    site.dates = known ? known->calendar : nullptr;
    if (known != nullptr && known->valid && !*known->valid) {
        // An ignored invalid symbol has no bars and needs no installed feed.
        if (!site.ignore_invalid) {
            throw coded<std::runtime_error>(RunFailureCode::request_symbol_invalid, {},
                                            "request.security: symbol '" + site.symbol
                                                + "' is invalid");
        }
        site.invalid = true;
        return;
    }
    const std::int64_t feed = find_symbol_feed(key, site.tf);
    if (feed < 0) {
        // The timeframe is an argument only when it is the run's own chart
        // timeframe (no requested timeframe), never the script's.
        RunFailureArgs missing;
        if (site.requested_tf.empty()) missing.emplace_back("timeframe", site.tf);
        missing_security_feed(site.symbol, site.tf, missing);
    }
    site.feed = static_cast<std::size_t>(feed);
    // Keep the exact requested ticker ID. No chart default belongs in
    // the request: missing text reads empty and missing numbers read NaN.
    SymInfo info;
    info.ticker = source::ticker_id_ticker(site.symbol);
    info.tickerid = site.symbol;
    info.currency.clear();
    info.basecurrency.clear();
    info.type.clear();
    info.timezone.clear();
    info.session.clear();
    info.session_kind.clear();
    info.volumetype.clear();
    info.description.clear();
    info.country.clear();
    info.session_corrections.clear();
    info.session_holidays.clear();
    info.mintick = std::numeric_limits<double>::quiet_NaN();
    info.pointvalue = known ? known->pointvalue : std::numeric_limits<double>::quiet_NaN();
    info.qty_step = 0.0;
    if (known != nullptr) {
        info.type = known->type;
        info.country = known->country;
        info.session_corrections = known->session_corrections;
        info.session_holidays = known->session_holidays;
        info.timezone = known->timezone;
        info.session = known->session;
        info.regular_hours = known->regular_hours;
        info.extended_hours = known->extended_hours;
        info.currency = known->currency;
        info.mintick = known->mintick;
        for (const auto& [name, text] : known->others)
            if (const auto member = ::pineforge::detail::symbol_text(name).first)
                info.*member = text;
    }
    site.syminfo = std::move(info);
    site.compared_in = 0;
    warn_of_requested_hours(*this, site.syminfo);
    auto& shared = dates[key];
    if (!shared.days) {
        shared.days = std::make_shared<ForeignSecuritySite::Days>();
        shared.days->feed = find_symbol_feed(key, "1D");
        shared.dates = site.dates;
        if (shared.dates && shared.days->feed >= 0) {
            const auto pos = static_cast<std::size_t>(shared.days->feed);
            const auto views = NativeExecutionConsumer::bound(*this).bar_views();
            const auto* slot = views.instrument_feed_count ? views.instrument_feeds[pos] : nullptr;
            const auto data = native_instrument_feed_view(installed_symbol_feed(pos), slot);
            shared.dates = std::make_shared<const internal::TradingSessions>(
                trading_sessions(*site.dates, data));
        }
    }
    site.days = shared.days;
    site.dates = shared.dates;
}

namespace {
// Every text of a symbol's record.
constexpr std::string SymInfo::* symbol_texts[] = {
    &SymInfo::ticker, &SymInfo::tickerid, &SymInfo::currency, &SymInfo::basecurrency, &SymInfo::type,
    &SymInfo::timezone, &SymInfo::session, &SymInfo::volumetype, &SymInfo::description, &SymInfo::country,
    &SymInfo::session_kind, &SymInfo::regular_hours, &SymInfo::extended_hours};
static_assert(sizeof(SymInfo) == std::size(symbol_texts) * sizeof(std::string) + sizeof(SessionCorrections)
                  + sizeof(SessionHolidays) + sizeof(PriceTickTable) + 3 * sizeof(double),
              "ForeignContext exchanges every fact of a symbol, a new one too");
}  // namespace

// Most texts are the same in both symbols and stay. The chart's don't change during an engine
// call, so which ones differ is looked up once in it. Inside another request of this kind the
// facts in force are those of that one, and they are compared each time.
void source::PineStrategyHost::exchange_facts(ForeignSecuritySite& site) noexcept {
    auto &one = syminfo_, &other = site.syminfo;
    const auto call = site.around ? 0 : tz_util::ZoneRestoreScope::calendar_generation();
    if (!call || site.compared_in != call) {
        static_assert(std::size(symbol_texts) <= sizeof(site.differing));
        site.compared_in = call;
        site.differences = 0;
        for (std::size_t at = 0; at < std::size(symbol_texts); ++at)
            if (one.*symbol_texts[at] != other.*symbol_texts[at])
                site.differing[site.differences++] = static_cast<std::uint8_t>(at);
    }
    for (std::size_t i = 0; i < site.differences; ++i) {
        const auto text = symbol_texts[site.differing[i]];
        (one.*text).swap(other.*text);
    }
    one.session_corrections.swap(other.session_corrections);
    one.session_holidays.swap(other.session_holidays);
    std::swap(one.tick_table, other.tick_table);
    std::swap(one.mintick, other.mintick);
    std::swap(one.pointvalue, other.pointvalue);
    std::swap(one.qty_step, other.qty_step);
}

// The requested context answers pine_bar_index(), time_close() and syminfo_.
struct source::PineStrategyHost::ForeignContext {
    PineStrategyHost& host;
    ForeignSecuritySite& site;
    ForeignContext(PineStrategyHost& h, ForeignSecuritySite& s) : host(h), site(s) {
        site.around = host.foreign_context_;
        host.exchange_facts(site);
        host.foreign_context_ = &site;
    }
    ~ForeignContext() {
        host.foreign_context_ = site.around;
        host.exchange_facts(site);
        site.around = nullptr;
    }
    ForeignContext(const ForeignContext&) = delete;
    ForeignContext& operator=(const ForeignContext&) = delete;
};

template<class Payload>
bool source::PineStrategyHost::run_foreign_site_bar(
        ForeignSecuritySite& site, const Bar& bar, std::int64_t close_ms,
        std::optional<ForeignContext>& context, const Payload& payload) {
    // The merge cursor counts every physical row. History and TA advance
    // only on admitted rows; named columns keep their physical addresses.
    const auto row = site.delivered++;
    if (outside_request_data(bar.timestamp) || bar.timestamp < site.first_bar_ms
        || behind_last_bars(bar.timestamp, site.first_bar_ms)) return false;
    site.column_row = row;
    const auto index = site.eval.feed_count++;
    site.close_ms = close_ms;
    if (!context) context.emplace(*this, site);
    // Scope the requested clock even without a daily row: the enclosing
    // chart can have the same zone and session but different trading days.
    auto& consumer = NativeExecutionConsumer::bound(*this);
    const NativeDayPartition* day = nullptr;
    if (auto& days = *site.days; days.feed >= 0) {
        const auto at = static_cast<std::size_t>(days.feed);
        const auto views = consumer.bar_views();
        const auto* slot = views.instrument_feed_count == 0 ? nullptr : views.instrument_feeds[at];
        const auto feed = native_instrument_feed_view(installed_symbol_feed(at), slot);
        if (const auto interval = daily_interval(feed, bar.timestamp);
            interval && interval->open <= bar.timestamp) {
            // Every bar of the symbol inside one daily bar has the same day.
            const auto generation = tz_util::ZoneRestoreScope::calendar_generation();
            auto* kept = std::find_if(std::begin(days.kept), std::end(days.kept), [&](const auto& one) {
                return generation && one.generation == generation && one.held.open == interval->open
                    && one.held.close == interval->close;
            });
            if (kept == std::end(days.kept)) {
                kept = &days.kept[days.next++ % std::size(days.kept)];
                internal::set_lone_day(kept->partition, syminfo_.timezone, syminfo_.session, *interval);
                kept->held = *interval;
                kept->generation = generation;
            }
            day = &kept->partition;
        }
    }
    const internal::AmbientDayPartitionScope partition(consumer.pump_ambient(), day);
    auto trading_days = scoped_trading_days();
    if (site.dates) {
        if (const auto* listed = dated_session(*site.dates, bar.timestamp))
            trading_days.bind_input_day({listed->first, listed->second});
    }
    internal::AmbientEmaSeedingScope warmup(consumer.pump_ambient(), true);
    // Every feed bar is complete. A bar outside the chart interval advances
    // the expression's history without publishing an array element.
    payload(bar, index, site.kind == ForeignSecuritySite::Kind::Scalar
                            || site.eval.current_sub_bar_count > 0);
    site.eval.current_bar = bar;  // Commit after the payload has read close[1].
    return true;
}

// The last day of the list that opens ahead of `ms`.
static const SessionDates::value_type* last_day_before(const SessionDates& days, std::int64_t ms) {
    const auto* const next = std::lower_bound(days.begin(), days.end(), ms,
        [](const auto& day, std::int64_t at) { return day.first < at; });
    return next == days.begin() ? nullptr : next - 1;
}

// Where a chart bar of a day, a week or a month ends by the list of all trading days: with the last of them that
// opens in it. Behind that the usual hours can trade on, behind an early close, over a day off or up to a late
// opening. One that closes behind the usual end begins the next bar, as with the night in front of a day off. None
// where the list doesn't have the next day, nor for a bar that opens with such a night: its interval is that of the
// bar before.
static std::optional<std::int64_t> end_by_list(std::int64_t open, const native_calendar::NativeInterval& bar,
                                               const SessionDates& days) {
    const auto* day = last_day_before(days, bar.next_period_open_ms);
    if (!day || day + 1 == days.end()) return std::nullopt;
    if (bar.next_period_open_ms < day->second) {
        if (day == days.begin()) return std::nullopt;
        --day;
    }
    return day->second <= std::max(open, bar.open_ms) ? std::nullopt : std::optional(day->second);
}

// A chart bar within the day that opens at `open` ends with its day on the list, where that closes ahead of `end`.
// In a long day each date has its own part. Behind the close a bar keeps its length.
static std::int64_t end_with_listed_day(std::int64_t open, std::int64_t end, const SessionDates& days,
                                        const SymInfo& symbol) {
    const auto* const day = last_day_before(days, end);
    if (!day) return end;
    const auto part = date_in_long_day(*day, std::max(open, day->first), symbol.timezone, symbol.session);
    const auto close = part ? part->second : day->second;
    return close <= open || end <= close ? end
        : std::min(end, last_moment(close, symbol.timezone, symbol.session));
}

// Whether the hours leave out the date of `ms`, such as a Saturday.
static bool on_left_out_date(std::int64_t ms, const SymInfo& symbol) {
    using Period = internal::TradingPeriod;
    const auto &tz = symbol.timezone, &session = symbol.session;
    const auto date = internal::session_trading_day_index(ms, tz, session)
        + internal::session_trading_date_shift_days(session);
    return Period::extra_day(date, tz, session) != Period::ExtraDay::none;
}

std::optional<std::int64_t> source::PineStrategyHost::end_by_rows(
        std::int64_t open, std::int64_t next_open, std::int64_t usual) const {
    using Days = internal::TradingCalendarScope;
    static const std::string day = "1D";
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    const auto* hours = native_calendar::kept_calendar(session, tz);
    // The count can end the bar with a day off that nobody told, or with one that lies inside it. The list of all
    // trading days has neither, and a market round the clock no days off.
    if (!symbol_calendar_.empty() || !native_aggregates_input_bars() || !hours
        || (hours->all_day() && !hours->declared_days() && !hours->dated())) return std::nullopt;
    const auto rows = scheduler_.retained_input();
    const auto* const next = std::lower_bound(rows.begin(), rows.end(), next_open,
        [](const Bar& row, std::int64_t ms) { return row.timestamp < ms; });
    if (next == rows.begin()) return std::nullopt;
    std::optional<std::int64_t> end;
    // A night apart from the day opens behind the last date that traded. In front of a day off the hours give the row
    // that opens with it another date, but where the next row opens with the night behind a date, that one traded. A
    // file with its days stamped at midnight doesn't tell that: its rows open by the hours here.
    if (next != rows.end() && native_calendar::splits_overnight(*hours)
        && !detail::run_consumer(*this).rows_moved_to_openings()) {
        const auto trading_days = scoped_trading_days();
        const auto last = Days::closing_day(next->timestamp - 1, tz, session);
        // Or it opens on the evening of the day off itself. That date was named off, or shorter rows have none in it.
        const auto named = Days::corrected_day(next->timestamp - 1, tz, session);
        const bool of_days = calendar_period_for(input_tf_) != CalendarPeriod::NONE;
        if (last && last->until == next->timestamp && !(named && named->carried)
            && (of_days || last->from <= std::prev(next)->timestamp)) end = last->close;
    }
    if (!end) end = own_close(std::prev(next)->timestamp, day);
    if (is_na(*end) || *end <= open || next_open < *end) return std::nullopt;
    // Where the data end nobody knows whether the counted days still come.
    return next != rows.end() || usual < *end ? end : std::nullopt;
}

// TradingView merges another symbol's bars into a chart bar by the chart bar's
// own period:
//   lookahead_off: the last requested bar closed by the chart bar's close;
//   lookahead_on: the last requested bar opened by the chart bar's opening;
//   an array: every requested bar closed inside the chart bar.
// That period is the chart bar's interval in the chart's calendar, so it does
// not matter whether the chart's bars came in or are cut from finer ones. A bar
// within the day closes where time_close shows it, as for a request of the chart's
// own symbol: in front of a break that the hours count, behind its last trade. A day
// that closes early cuts it there, by hours of its own or by the list of all trading days
// (end_with_listed_day). As recorded on TradingView, such a bar shows what ends at the cut
// and nothing that ends behind it, and an array has no element from there. On a
// calendar (D/W/M) chart the bar also spans time to time_close. With a list of all trading days
// it ends with the last one in it (end_by_list). Without one its rows can show that the
// night in front of a day off opens the next bar: then it ends with the day before that night,
// and the next one with the day for which the night counts.
// As recorded on TradingView, a daily bar can have a timestamp in a
// break before its session opens. For example, a daily stamp can be at 17:00
// ET, inside the break of the 1800-1700 session, and the calendar reads such a
// label as the session that closes at it: a lookahead-off request would read
// one bar late, a lookahead-on hourly one a session early. lookahead_on of a
// D/W/M timeframe, which TradingView aligns by trading date (the requested bar
// opening inside the chart bar there), keeps the calendar's reading.
// Inside another request the bar of that one stands for the chart bar, from its own
// opening to its own close.
std::int64_t source::PineStrategyHost::foreign_merge_limit(
        const ForeignSecuritySite& site, MergingChartBar& chart) const {
    if (chart.asks_until) return site.lookahead ? chart.open_ms : *chart.asks_until;
    const bool array = site.kind == ForeignSecuritySite::Kind::IntrabarArray;
    const bool within_day = script_tf_seconds_ > 0 && script_tf_seconds_ < kSecPerDay;
    if (!chart.usual_close_ms && (array || (chart.calendar && !site.lookahead))) {
        // By the usual hours, whether the chart bar opens or its script runs.
        const internal::TradingCalendarScope no_list(nullptr, nullptr, nullptr);
        const internal::AmbientDayPartitionScope no_days(
            NativeExecutionConsumer::bound(*this).pump_ambient(), nullptr);
        chart.usual_close_ms = chart_bar_end(chart.open_ms).value_or(na<std::int64_t>());
    }
    const bool closes_early = !symbol_calendar_.empty() || !syminfo_.session_corrections.empty();
    if (array && !chart.calendar && !(within_day && closes_early)) return *chart.usual_close_ms;
    if (!site.lookahead && within_day) {
        if (!chart.shown_close_ms) {
            // A date with hours of its own ends its last chart bar with them, and so does a day of the list.
            const internal::TradingCalendarScope own_hours(nullptr, nullptr, &syminfo_);
            const internal::AmbientDayPartitionScope no_days(
                NativeExecutionConsumer::bound(*this).pump_ambient(), nullptr);
            auto end = chart_bar_end(chart.open_ms);
            // The hours tell nothing of a date that they leave out, such as a Saturday, nor of a break in it. The list
            // of all trading days has the date, and the bar ends where time_close shows it there.
            if (dated_session(symbol_calendar_, chart.open_ms) && on_left_out_date(chart.open_ms, syminfo_)) {
                const auto trading_days = scoped_trading_days();
                end = chart_bar_end(chart.open_ms);
            }
            // The usual length takes a search of the calendar: only for a bar that the hours don't hold.
            chart.shown_close_ms = end_with_listed_day(chart.open_ms,
                end ? *end : end_of_bar(chart.open_ms, chart.open_ms, script_tf_), symbol_calendar_, syminfo_);
        }
        // The usual hours end an array also on a day off that trades.
        return array ? std::min(*chart.usual_close_ms, *chart.shown_close_ms) : *chart.shown_close_ms;
    }
    if (!std::exchange(chart.asked, true))
        chart.interval = NativeExecutionConsumer::bound(*this).script_calendar_interval(chart.open_ms);
    const auto& interval = chart.interval;
    // An early or a late bar lies outside the hours.
    if (!chart.calendar && (!interval || interval->last_traded_close_ms <= chart.open_ms)
        && !(site.lookahead && calendar_period_for(site.tf) != CalendarPeriod::NONE))
        return site.lookahead ? chart.open_ms : end_of_bar(chart.open_ms, chart.open_ms, script_tf_);
    auto limit = !interval ? chart.open_ms
        : site.lookahead ? interval->open_ms : interval->last_traded_close_ms;
    if (!chart.calendar) return limit;
    // Such a bar can be that of a date which the hours leave out, or the first one behind it.
    if (site.lookahead) limit = std::max(limit, evening_behind_left_out(chart.open_ms).value_or(limit));
    else if (const auto day = left_out_day(chart.open_ms)) return day->spans.back().second;
    if (!site.lookahead) {
        // Several days are over where their time_close says, with the last one that trades. The interval goes on up to
        // the next bar, over days off and behind an early close, and for the chart's own bars it counts without the
        // list.
        const auto& frame = chart_clock_.frame;
        const bool several_days = chart_clock_.period == CalendarPeriod::DAY && frame && frame->count() > 1;
        if (!chart.listed_close_ms) {
            const auto end = !interval ? std::nullopt
                : several_days ? end_by_rows(chart.open_ms, interval->next_period_open_ms, *chart.usual_close_ms)
                : end_by_list(chart.open_ms, *interval, symbol_calendar_);
            chart.listed_close_ms = end.value_or(na<std::int64_t>());
        }
        if (!is_na(*chart.listed_close_ms)) return *chart.listed_close_ms;
        const auto usual = *chart.usual_close_ms;
        const auto next = NativeExecutionConsumer::bound(*this).early_opening_behind(chart.open_ms);
        const bool ends_early = next && chart.open_ms < limit && limit < *next && *next < usual;
        if (is_na(usual) || ends_early) return limit;
        // The stamp of a week or a month can lie inside it and ahead of its first session, as at midnight behind a day
        // off. The interval there goes by the usual hours alone, also over a day off at its end.
        const bool opens = !interval || chart.open_ms == interval->open_ms
            || chart.open_ms == interval->eligible_open_ms;
        return several_days || !(opens || native_aggregates_input_bars()) ? usual : std::max(limit, usual);
    }
    if (calendar_period_for(site.tf) == CalendarPeriod::NONE) limit = std::max(limit, chart.open_ms);
    return limit;
}

source::PineStrategyHost::MergingChartBar source::PineStrategyHost::merging_chart_bar(
        std::int64_t open_ms) const {
    MergingChartBar chart{};
    chart.open_ms = open_ms;
    chart.calendar = calendar_period_for(script_tf_) != CalendarPeriod::NONE;
    return chart;
}

void source::PineStrategyHost::look_back(MergingChartBar& chart) const {
    using Days = internal::TradingCalendarScope;
    chart.looked_back = true;
    const auto trading_days = scoped_trading_days();
    const auto last = NativeExecutionConsumer::bound(*this).last_bar_before(*this, chart.open_ms);
    if (!last) return;
    chart.pause = MergingChartBar::Pause{last->end_ms, last->date};
    // Where nothing is listed the usual hours alone say when they trade again.
    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
    (void)Days::corrected_day(last->end_ms, tz, session);
    const auto quiet = Days::quiet_around(last->end_ms, tz, session);
    const auto* hours = native_calendar::kept_calendar(session, tz);
    if (!hours || !quiet.holds(last->end_ms)) return;
    if (const auto next = native_calendar::next_traded(*hours, last->end_ms,
                                                       native_calendar::window_calendar_memo(*hours)))
        chart.pause->until = std::min(*next, quiet.until);
}

template<class Payload>
int source::PineStrategyHost::merge_foreign_site(
        ForeignSecuritySite& site, int site_id, MergingChartBar& chart, const Payload& payload) {
    int shown = 0;
    if (site.invalid) return shown;
    const auto limit = foreign_merge_limit(site, chart);
    if (limit < site.due_ms) return shown;
    const bool array = site.kind == ForeignSecuritySite::Kind::IntrabarArray;
    // A week or a month that the run joins opens with its first day that trades, as its time shows. The
    // other symbol can trade ahead of that day.
    auto chart_open_ms = chart.open_ms;
    if (array && chart.calendar && !chart.asks_until) {
        if (!std::exchange(chart.asked, true))
            chart.interval = NativeExecutionConsumer::bound(*this).script_calendar_interval(chart.open_ms);
        if (chart.interval) chart_open_ms = std::max(chart_open_ms, chart.interval->open_ms);
    }
    const auto views = NativeExecutionConsumer::bound(*this).bar_views();
    const auto* slot = views.instrument_feed_count == 0
        ? nullptr : views.instrument_feeds[site.feed];
    const auto feed = native_instrument_feed_view(installed_symbol_feed(site.feed), slot);
    site.due_ms = std::numeric_limits<std::int64_t>::max();
    bool can_be_late = site_id >= 0 && !array && !site.lookahead;
    std::optional<ForeignContext> context;
    while (static_cast<std::size_t>(site.delivered) < feed.bars.size) {
        const auto at = static_cast<std::size_t>(site.delivered);
        const Bar& bar = feed.bars.data[at];
        const auto close = feed.close_ms[at];
        if (const auto due = site.lookahead ? bar.timestamp : close; due > limit) {
            site.due_ms = due;
            break;
        }
        // The child belongs to the interval
        // whose open precedes its close and whose end includes it.
        const int counts = !array || close > chart_open_ms;
        if (array) site.eval.current_sub_bar_count = shown + counts;
        // It closed before this chart bar opened. If the chart's hours trade up to that
        // close, a bar of the chart was due there and would have shown it. The first such
        // close counts for the whole pause. Mostly there is none, since the hours are shut.
        if (can_be_late && close <= chart_open_ms
            && !outside_request_data(bar.timestamp) && bar.timestamp >= site.first_bar_ms) {
            context.reset();  // the chart's own hours
            try {
                if (!chart.looked_back) look_back(chart);
                can_be_late = chart.pause && chart.pause->until < chart_open_ms;
                if (can_be_late && close > chart.pause->until) {
                    using Days = internal::TradingCalendarScope;
                    const auto trading_days = scoped_trading_days();
                    const auto &tz = syminfo_.timezone, &session = syminfo_.session;
                    // Behind the close that the list of all trading days names no bar was due, either.
                    can_be_late = !session_trades_at(session, tz, close - 1)
                        || Days::passed_close(close - 1, tz, session);
                    if (!can_be_late)
                        NativeExecutionConsumer::bound(*this).count_late_end(site_id, site.tf, chart.pause->date);
                }
            } catch (...) {
                NativeExecutionConsumer::mark_run_warnings_unavailable(*this);
            }
        }
        if (run_foreign_site_bar(site, bar, close, context, payload)) shown += counts;
    }
    return shown;
}

void source::PineStrategyHost::merge_foreign_security_sites(std::int64_t chart_open_ms) {
    auto chart = merging_chart_bar(chart_open_ms);
    for (auto& entry : foreign_security_sites_) {
        const int sec_id = entry.first;
        ForeignSecuritySite& site = entry.second;
        const int shown = merge_foreign_site(site, sec_id, chart,
            [&](const Bar& bar, std::int64_t index, bool publish) {
                PineRequestCallerScope caller_scope(
                    *this, request_foreign_caller(sec_id, index), 0);
                dispatch_pine_request(site.eval, bar, publish, index, true);
            });
        const bool array = site.kind == ForeignSecuritySite::Kind::IntrabarArray;
        if (shown == 0 && (array || (site.gaps && !site.invalid))) clear_security(sec_id);
    }
}

source::PineRuntimeSecurityCursor source::PineStrategyHost::make_runtime_security_cursor(
        const std::string& symbol, const std::string& timeframe, bool lookahead, bool gaps,
        bool lower_array, bool heikinashi, bool ignore_invalid_symbol, double count) const {
    if (names_chart_symbol(symbol))
        return make_runtime_security_cursor(timeframe, lookahead, gaps, lower_array, heikinashi, count);
    require_security_timeframe(timeframe, lower_array ? "security_lower_tf" : "security");
    PineRuntimeSecurityCursor cursor;
    cursor.timeframe = canonical_symbol_timeframe(runtime_security_timeframe(timeframe));
    if (lower_array) {
        request_timeframe_seconds(cursor.timeframe, true);
        check_chart_bound(cursor.timeframe);
    }
    require_input_timeframe(input_tf_);
    cursor.chart_timeframe = calling_timeframe();
    cursor.timezone = syminfo_.timezone;
    cursor.session = syminfo_.session;
    cursor.lookahead_on = lookahead;
    cursor.gaps_on = gaps;
    cursor.lower_array = lower_array;
    cursor.heikinashi = heikinashi;
    cursor.other_ = std::make_shared<PineOtherSymbolRequest>();
    auto& site = cursor.other_->site;
    if (lower_array) site.kind = ForeignSecuritySite::Kind::IntrabarArray;
    site.symbol = symbol;
    site.requested_tf = running_request() ? cursor.timeframe : timeframe;
    site.lookahead = lookahead && !lower_array;
    site.ignore_invalid = ignore_invalid_symbol;
    site.bar_limit = count;
    cursor.request_owner_ = const_cast<PineStrategyHost*>(this);
    cursor.request_run_ = adapter_.run_counter_;
    cursor.request_instance = request_next_runtime_instance_++;
    return cursor;
}

void source::PineStrategyHost::feed_other_symbol(
        PineRuntimeSecurityCursor& cursor, std::int64_t input_ms, bool own_bar,
        const std::function<void()>& begin_chart,
        const PineRuntimeSecurityCursor::Delivery& deliver) {
    const auto& consumer = NativeExecutionConsumer::bound(*this);
    const auto* const asks = running_request();
    auto chart_open_ms = input_ms;
    if (asks) {
        chart_open_ms = calling_open_ms(*asks);
    } else {
        if (!own_bar && native_aggregates_input_bars()) {
            const auto chart_bar = consumer.script_calendar_interval(input_ms);
            if (!chart_bar) return;
            chart_open_ms = chart_bar->open_ms;
        }
        chart_open_ms = consumer.request_open_for(chart_open_ms);
    }
    if (cursor.chart_open == chart_open_ms) return;  // one more input of the same bar
    auto& site = cursor.other_->site;
    if (cursor.chart_open == std::numeric_limits<std::int64_t>::min()) {
        std::optional<ChartContext> by_chart;  // its end tells which bars are the last ones
        if (foreign_context_) by_chart.emplace(*this);
        SymbolDates dates;
        open_foreign_security_site(-1, site, dates);
        cursor.first_bar_ms = site.first_bar_ms = first_of_last_rows(site, site.bar_limit);
    }
    cursor.chart_open = chart_open_ms;
    cursor.sub_bar_index = 0;
    begin_chart();
    auto chart = merging_chart_bar(chart_open_ms);
    if (asks) chart.asks_until = foreign_context_ ? time_close() : calling_bar_end();
    merge_foreign_site(site, cursor.warned_site_, chart,
        [&](const Bar& bar, std::int64_t index, bool shown) {
            site.eval.ta_bar_index = index;
            deliver(bar, shown);
        });
    cursor.next_row = static_cast<std::size_t>(site.delivered);
}

double source::PineStrategyHost::security_column_value(int sec_id,
                                                       const std::string& name) const {
    const auto found = foreign_security_sites_.find(sec_id);
    if (found == foreign_security_sites_.end()) return std::numeric_limits<double>::quiet_NaN();
    const ForeignSecuritySite& site = found->second;
    if (site.column_row < 0 || site.feed >= symbol_feed_views_.size())
        return std::numeric_limits<double>::quiet_NaN();
    const NativeInstrumentFeed& feed = installed_symbol_feed(site.feed);
    const auto at = static_cast<std::size_t>(site.column_row);
    for (const auto& column : feed.columns) {
        if (column.name != name) continue;
        return at < column.values.size() ? column.values[at]
                                         : std::numeric_limits<double>::quiet_NaN();
    }
    return std::numeric_limits<double>::quiet_NaN();
}

double source::PineStrategyHost::recorded_series_value(const std::string& key) const {
    const auto found = recorded_series_.find(key);
    if (found == recorded_series_.end()) {
        throw coded<std::runtime_error>(RunFailureCode::recorded_request_missing, {},
                                        "request data: no recorded series is installed for key '"
                                            + key + "'");
    }
    const RecordedSeries& series = found->second;
    std::size_t first = 0, last = series.rows.size();
    while (first < last) {
        const auto middle = first + (last - first) / 2;
        if (series.rows[middle].open_ms < current_bar_.timestamp) first = middle + 1;
        else last = middle;
    }
    if (first == series.rows.size())
        return std::numeric_limits<double>::quiet_NaN();
    const RecordedSeriesRow row = series.rows[first];
    return row.open_ms == current_bar_.timestamp
        ? row.value : std::numeric_limits<double>::quiet_NaN();
}

// ---- the request-data doors ------------------------------------------------

bool source::PineStrategyHost::set_symbol_feed(const std::string& key,
                                               const std::string& timeframe,
                                               const Bar* bars, const int64_t* close_ms,
                                               int n) {
    guard_native_mutation("set_symbol_feed");
    const auto refuse = [this](const char* reason, const std::string& why,
                               const char* field = nullptr) {
        RunFailureArgs args{{"reason", reason}};
        if (field) args.emplace_back("field", field);
        note_run_failure(*this, "strategy_set_symbol_feed: " + why,
                         RunFailureCode::symbol_feeds_refused, args);
        return false;
    };
    if (run_in_progress(*this)) return refuse("run_in_progress", kRunInProgress);
    if (key.empty()) return refuse("empty_key", "empty symbol key");
    if (listing_in_other_case(key) != key) return refuse("listing_case_duplicate", "'" + key + "' is installed in other case");
    const std::string tf = canonical_symbol_timeframe(timeframe);
    if (tf.empty() || !native_calendar::parse_timeframe(tf))
        return refuse("timeframe_unparsable", "timeframe '" + timeframe + "' does not parse");
    if (n < 0 || (n > 0 && (bars == nullptr || close_ms == nullptr)))
        return refuse("invalid_bars", "invalid bar array");
    const std::int64_t existing = find_symbol_feed(key, tf);
    // n == 0 is a symbol with no bars over the run (a feed file with a header
    // only): installed, so its sites read na rather than fail as unfed. The
    // feed is built inside the one-feed list it is judged in, then moved out.
    std::vector<NativeInstrumentFeed> judged_feeds(1);
    NativeInstrumentFeed& feed = judged_feeds.front();
    feed.instrument = key;
    feed.tf = tf;
    if (n > 0) {
        feed.bars.assign(bars, bars + n);
        feed.close_ms.assign(close_ms, close_ms + n);
    }
    // The kernel's own judgement of the feed, so a refusal names its field
    // here rather than at the next begin.
    const auto judged = validate_native_instrument_feeds(judged_feeds);
    if (!judged) {
        return refuse("kernel_refused", "feed refused (NativeRunSpecError "
                      + std::to_string(static_cast<int>(judged.error)) + ", field "
                      + std::to_string(static_cast<int>(judged.field)) + ")",
                      instrument_feed_field_name(judged.field));
    }
    // Every refusal above reads keys only; a store whose bytes are lent
    // (restore_symbol_feeds) gets them back before one of its feeds changes.
    if (const std::string why = restore_symbol_feeds_reason(existing); !why.empty())
        return refuse("restore_failed", why);
    if (existing >= 0) {
        const std::size_t at = static_cast<std::size_t>(existing);
        symbol_feeds_[at] = std::move(feed);
    } else {
        symbol_feeds_.reserve(symbol_feeds_.size() + 1);
        prepare_symbol_view();
        symbol_feeds_.push_back(std::move(feed));
        symbol_feed_views_.push_back({});
    }
    refresh_symbol_data_digest();
    clear_run_failure(*this);
    return true;
}

void source::PineStrategyHost::prepare_symbol_view() {
    const auto& consumer = NativeExecutionConsumer::bound(*this);
    symbol_feed_views_.configure_empty(consumer.host_windows().feed_window_bytes,
        consumer.report_scratch_directory(*this), scratch_io_policy_config(),
        ::pineforge::detail::Store::instruments);
    symbol_feed_views_.prepare_append();
}

bool source::PineStrategyHost::set_symbol_feed_column(const std::string& key,
                                                      const std::string& timeframe,
                                                      const std::string& name,
                                                      const double* values, int n) {
    guard_native_mutation("set_symbol_feed_column");
    const auto refuse = [this](const char* reason, const std::string& why,
                               const char* field = nullptr) {
        RunFailureArgs args{{"reason", reason}};
        if (field) args.emplace_back("field", field);
        note_run_failure(*this, "strategy_set_symbol_feed_column: " + why,
                         RunFailureCode::symbol_feeds_refused, args);
        return false;
    };
    if (run_in_progress(*this)) return refuse("run_in_progress", kRunInProgress);
    const std::int64_t found = find_symbol_feed(key, canonical_symbol_timeframe(timeframe));
    if (found < 0) {
        return refuse("no_feed", "no feed is installed for symbol '" + key + "' at timeframe '"
                      + timeframe + "'");
    }
    if (name.empty()) return refuse("empty_column", "empty column name");
    // The refusals above read keys only; the count check below reads the
    // feed's bars, so a lent store gets its bytes back first.
    if (const std::string why = restore_symbol_feeds_reason(); !why.empty())
        return refuse("restore_failed", why);
    NativeInstrumentFeed& feed = symbol_feeds_[static_cast<std::size_t>(found)];
    const auto data = native_instrument_feed_view(feed, nullptr);
    const std::size_t feed_count = static_cast<std::size_t>(found) < symbol_feed_views_.size()
        && symbol_feed_views_[static_cast<std::size_t>(found)].present
        ? symbol_feed_views_[static_cast<std::size_t>(found)].size : data.bars.size;
    if (n < 0 || static_cast<std::size_t>(n) != feed_count || (n > 0 && values == nullptr))
        return refuse("column_length", "column '" + name + "' has " + std::to_string(n)
                      + " values for " + std::to_string(feed_count) + " bars");
    // The kernel's judgement of the name, here rather than at the next begin:
    // a feed of the same key without bars carries it (the count is checked
    // above, and no column value is refused).
    NativeInstrumentFeed named;
    named.instrument = feed.instrument;
    named.tf = feed.tf;
    named.columns.push_back(NativeInstrumentColumn{name, {}});
    if (const auto judged = validate_native_instrument_feeds({named}); !judged) {
        return refuse("column_refused", "column '" + name + "' refused (NativeRunSpecError "
                      + std::to_string(static_cast<int>(judged.error)) + ", field "
                      + std::to_string(static_cast<int>(judged.field)) + ")",
                      instrument_feed_field_name(judged.field));
    }
    NativeInstrumentColumn column{name, n > 0 ? std::vector<double>(values, values + n)
                                              : std::vector<double>{}};
    bool replaced = false;
    for (auto& existing : feed.columns) {
        if (existing.name != name) continue;
        existing = std::move(column);
        replaced = true;
        break;
    }
    if (!replaced) feed.columns.push_back(std::move(column));
    refresh_symbol_data_digest();
    clear_run_failure(*this);
    return true;
}

bool source::PineStrategyHost::set_symbol_facts(const std::string& key,
                                                const std::string& field,
                                                const std::string& value) {
    guard_native_mutation("set_symbol_facts");
    const auto refuse = [this](const char* reason, const std::string& why) {
        note_run_failure(*this, "strategy_set_symbol_facts: " + why,
                         RunFailureCode::symbol_feeds_refused, {{"reason", reason}});
        return false;
    };
    if (run_in_progress(*this)) return refuse("run_in_progress", kRunInProgress);
    if (key.empty()) return refuse("empty_key", "empty symbol key");
    if (listing_in_other_case(key) != key) return refuse("listing_case_duplicate", "'" + key + "' is installed in other case");
    SymbolFacts candidate = symbol_facts_.count(key) ? symbol_facts_[key] : SymbolFacts{};
    if (field == "canonical" || field == "tickerid" || field == "pro_name") {
        (field == "pro_name" ? candidate.pro_name : candidate.canonical) = value;
    } else if (field == "valid") {
        if (value == "true") candidate.valid = true;
        else if (value == "false") candidate.valid = false;
        else return refuse("valid_not_boolean",
                           "valid must be \"true\" or \"false\", got '" + value + "'");
    } else if (field == "type") {
        candidate.type = value;
    } else if (field == "country") {
        candidate.country = value;
    } else if (field == "session_corrections") {
        const auto date = parse_session_date(std::string_view(value).substr(0, 8));
        if (!date || value.size() < 9 || value[8] != '=')
            return refuse("session_date_invalid", "expected yyyymmdd=session");
        candidate.session_corrections.emplace_back(date, value.substr(9));
    } else if (field == "session_holidays") {
        const auto date = parse_session_date(value);
        if (!date) return refuse("session_date_invalid", "expected yyyymmdd");
        candidate.session_holidays.push_back(date);
    } else if (field == "session_calendar") {
        // Replace the whole list only after every pair has been checked.
        const auto invalid = [this] {
            note_run_failure(*this, "strategy_set_symbol_facts: expected ordered open_ms,close_ms rows",
                             RunFailureCode::symbol_metadata_rejected, {{"field", "session_calendar"}});
            return false;
        };
        internal::TradingSessions days;
        const char* row = value.data();
        const char* end = row + value.size();
        while (row != end) {
            std::int64_t open, close;
            const auto left = std::from_chars(row, end, open);
            if (left.ec != std::errc{} || left.ptr == end || *left.ptr != ',') return invalid();
            const auto right = std::from_chars(left.ptr + 1, end, close);
            if (right.ec != std::errc{} || (right.ptr != end && *right.ptr != '\n')) return invalid();
            days.emplace_back(open, close);
            row = right.ptr == end ? end : right.ptr + 1;
        }
        if (!ordered_sessions(days)) return invalid();
        candidate.calendar = days.empty() ? nullptr
            : std::make_shared<const internal::TradingSessions>(std::move(days));
    } else if (field == "timezone") {
        candidate.timezone = value;
    } else if (field == "session" || field == "regular_hours" || field == "extended_hours") {
        const bool usual = field == "session";
        // The text alone is judged here: the timezone can still follow.
        if (!native_calendar::parse_session(value, {})) {
            note_run_failure(*this, "strategy_set_symbol_facts: invalid " + field + " '" + value + "'"
                                 + (usual ? ": write hours such as 0930-1600 or 24x7, and the kind in session_kind" : ""),
                             RunFailureCode::symbol_metadata_rejected, {{"field", "session"}});
            return false;
        }
        (usual ? candidate.session : field == "regular_hours" ? candidate.regular_hours
                                                              : candidate.extended_hours) = value;
    } else if (field == "currency") {
        candidate.currency = value;
    } else if (field == "mintick" || field == "pointvalue") {
        double& number = field == "mintick" ? candidate.mintick : candidate.pointvalue;
        if (!parse_fact_number(value, number) || !std::isfinite(number) || number <= 0.0) {
            const auto why = field + " must be a positive decimal, got '" + value + "'";
            if (field == "mintick") return refuse("mintick_invalid", why);
            note_run_failure(*this, "strategy_set_symbol_facts: " + why,
                             RunFailureCode::symbol_metadata_rejected, {{"field", "point_value"}});
            return false;
        }
    } else if (field.empty()) {
        return refuse("unknown_field", "a field needs a name");
    } else {
        if (field == "session_kind" && value != "regular" && value != "extended") {
            note_run_failure(*this, "strategy_set_symbol_facts: session_kind must be \"regular\" or "
                             "\"extended\", got '" + value + "'",
                             RunFailureCode::symbol_metadata_rejected, {{"field", "session"}});
            return false;
        }
        candidate.others[field] = value;
    }
    // The digest below reads the feeds' sizes: a lent store gets its bytes
    // back first, after every refusal.
    if (const std::string why = restore_symbol_feeds_reason(); !why.empty())
        return refuse("restore_failed", why);
    symbol_facts_[key] = std::move(candidate);
    refresh_symbol_data_digest();
    clear_run_failure(*this);
    return true;
}

bool source::PineStrategyHost::set_recorded_series(const std::string& key,
                                                   const int64_t* chart_open_ms,
                                                   const double* values, int n) {
    return set_recorded_series_impl(key, chart_open_ms, values, n, std::nullopt);
}

bool source::PineStrategyHost::set_recorded_series(const std::string& key,
                                                   const int64_t* chart_open_ms,
                                                   const double* values, int n,
                                                   std::size_t cache_capacity_bytes) {
    return set_recorded_series_impl(key, chart_open_ms, values, n, cache_capacity_bytes);
}

struct source::PineStrategyHost::SeriesAccounting {
    using Source = ::pineforge::detail::RunCacheSource;
    explicit SeriesAccounting(const PineStrategyHost* host)
        : input{host, [](const void* owner) noexcept {
              return static_cast<const PineStrategyHost*>(owner)->recorded_series_resident_bytes();
          }}, registration(input) {}
    Source::RetainedInput input;
    Source registration;
    std::uint64_t fixed_bytes = 0;
};

std::uint64_t source::PineStrategyHost::recorded_series_resident_bytes() const noexcept {
    auto bytes = series_accounting_->fixed_bytes;
    for (const auto& item : recorded_series_) {
        const auto& tape = item.second;
        bytes = OwnedStorageUsage::sum(bytes, tape.external_bytes);
        // A projection allocates lazily and can be resized at the next
        // admission. Count its allocated payload and tags, not its limit.
        bytes = OwnedStorageUsage::sum(bytes, tape.rows.cache_stats().current_bytes);
    }
    return bytes;
}

void source::PineStrategyHost::publish_recorded_series(
        const std::string& key, RecordedSeries&& series, std::uint64_t external_bytes) {
    // All validation and fallible provider reads precede replacement.
    const auto digest = calculate_symbol_data_digest(&key, &series);
    const auto allocation = recorded_series_.get_allocator();
    if (!series_accounting_) {
        const auto scope = NativeExecutionConsumer::bound(*this).input_cache_scope();
        series_accounting_ = std::allocate_shared<SeriesAccounting>(allocation, this);
    }
    // The existing node survives replacement. Moving the new projection
    // over the old one drops its cache and its shared reader immediately.
    const auto at = recorded_series_.try_emplace(key).first;
    auto& installed = at->second;
    static_cast<RecordedSeries&>(installed) = std::move(series);
    OwnedStorage name;
    ::pineforge::observe_owned_storage(name, at->first);
    const auto name_usage = name.usage();
    installed.external_bytes = name_usage.complete()
        ? OwnedStorageUsage::sum(external_bytes, name_usage.resident_bytes())
        : std::numeric_limits<std::uint64_t>::max();
    symbol_data_digest_ = digest;
    // Rebound map nodes include inline strings and projection controls.
    // The same allocation ledger owns the built-in providers and their
    // shared control blocks. Its reusable slots are themselves live bytes.
    OwnedStorage storage;
    allocation.observe_owned_storage(storage);
    const auto usage = storage.usage();
    series_accounting_->fixed_bytes = usage.complete() ? usage.resident_bytes()
        : std::numeric_limits<std::uint64_t>::max();
}

bool source::PineStrategyHost::set_recorded_series_impl(
        const std::string& key, const int64_t* chart_open_ms, const double* values, int n,
        std::optional<std::size_t> cache_capacity_bytes) {
    guard_native_mutation("set_recorded_series");
    const auto refuse = [this](const char* reason, const std::string& why) {
        note_run_failure(*this, "strategy_set_recorded_series: " + why,
                         RunFailureCode::recorded_request_refused, {{"reason", reason}});
        return false;
    };
    if (run_in_progress(*this)) return refuse("run_in_progress", kRunInProgress);
    if (key.empty()) return refuse("empty_key", "empty key");
    if (n < 0 || (n > 0 && (chart_open_ms == nullptr || values == nullptr)))
        return refuse("invalid_arrays", "invalid arrays");
    for (int i = 1; i < n; ++i) {
        if (chart_open_ms[i] <= chart_open_ms[i - 1])
            return refuse("times_not_increasing",
                          "chart open times must be strictly increasing (row "
                          + std::to_string(i) + ")");
    }
    // n == 0 is a request that returned na on every chart bar (a tape with a
    // header only): installed, so every read is na rather than a failure.
    pineforge::detail::FeedProjectionBuilder<RecordedSeriesRow> builder(report_scratch_directory(), true);
    const auto allocation = recorded_series_.get_allocator();
    for (int i = 0; i < n; ++i)
        builder.append(RecordedSeriesRow{chart_open_ms[i], values[i]}, allocation);
    RecordedSeries series{builder.finish(cache_capacity_bytes.value_or(
        pineforge::detail::kFeedProjectionCacheBytes), allocation), cache_capacity_bytes};
    // As in set_symbol_facts: the bytes back before the digest, after every
    // refusal.
    if (const std::string why = restore_symbol_feeds_reason(); !why.empty())
        return refuse("restore_failed", why);
    OwnedStorage extra;
    if (const auto* scratch = dynamic_cast<const ::pineforge::detail::ScratchFeedReader<RecordedSeriesRow>*>(
            series.rows.reader().get()))
        scratch->observe_owned_storage(extra);
    const auto usage = extra.usage();
    // The borrowed arena and disk extent are backing, not resident
    // allocations. Never report a partial charge on observer failure.
    const auto failed = usage.unsupported
        & static_cast<std::uint64_t>(OwnedStorageUnsupported::observation_allocation);
    publish_recorded_series(key, std::move(series), failed || usage.overflow
        ? std::numeric_limits<std::uint64_t>::max() : usage.resident_bytes());
    clear_run_failure(*this);
    return true;
}

bool source::PineStrategyHost::set_recorded_series_reader(
        const std::string& key, std::shared_ptr<const FeedReader<RecordedSeriesRow>> reader) {
    return set_recorded_series_reader_impl(key, std::move(reader), std::nullopt);
}

bool source::PineStrategyHost::set_recorded_series_reader(
        const std::string& key, std::shared_ptr<const FeedReader<RecordedSeriesRow>> reader,
        std::size_t cache_capacity_bytes) {
    return set_recorded_series_reader_impl(key, std::move(reader), cache_capacity_bytes);
}

bool source::PineStrategyHost::set_recorded_series_reader_with_bytes(
        const std::string& key, std::shared_ptr<const FeedReader<RecordedSeriesRow>> reader,
        std::uint64_t reader_bytes, std::optional<std::size_t> cache_capacity_bytes) {
    return set_recorded_series_reader_impl(key, std::move(reader), cache_capacity_bytes, reader_bytes);
}

bool source::PineStrategyHost::set_recorded_series_reader_impl(
        const std::string& key, std::shared_ptr<const FeedReader<RecordedSeriesRow>> reader,
        std::optional<std::size_t> cache_capacity_bytes, std::uint64_t reader_bytes) {
    guard_native_mutation("set_recorded_series_reader");
    const auto refuse = [this](const char* reason, const std::string& why) {
        note_run_failure(*this, "set_recorded_series_reader: " + why,
                         RunFailureCode::recorded_request_refused, {{"reason", reason}});
        return false;
    };
    if (run_in_progress(*this)) return refuse("run_in_progress", kRunInProgress);
    if (key.empty()) return refuse("empty_key", "empty key");
    if (!reader) return refuse("invalid_arrays", "missing reader");
    RecordedSeries series{pineforge::detail::FeedProjection<RecordedSeriesRow>(
        std::move(reader), cache_capacity_bytes.value_or(
            pineforge::detail::kFeedProjectionCacheBytes)), cache_capacity_bytes};
    std::int64_t previous = 0;
    for (std::size_t i = 0; i < series.rows.size(); ++i) {
        const auto open = series.rows[i].open_ms;
        if (i && open <= previous)
            return refuse("times_not_increasing",
                          "chart open times must be strictly increasing (row "
                          + std::to_string(i) + ")");
        previous = open;
    }
    if (const std::string why = restore_symbol_feeds_reason(); !why.empty())
        return refuse("restore_failed", why);
    publish_recorded_series(key, std::move(series), reader_bytes);
    clear_run_failure(*this);
    return true;
}

// The facts and tapes as the extension folds them, and the feeds' keys and
// sizes (their bars are the projected spec's, which the continuation digest
// folds). Taken whenever the stores change, never during a run.
void source::PineStrategyHost::refresh_symbol_data_digest() {
    symbol_data_digest_ = calculate_symbol_data_digest();
}

std::uint64_t source::PineStrategyHost::calculate_symbol_data_digest(
        const std::string* replacement_key, const RecordedSeries* replacement) const {
    BrokerStateHashSink f;
    f.u(symbol_feed_views_.size());
    for (std::size_t i = 0; i < symbol_feed_views_.size(); ++i) {
        const auto& feed = installed_symbol_feed(i);
        f.s(feed.instrument);
        f.s(feed.tf);
        const auto data = native_instrument_feed_view(feed, nullptr);
        const auto slot = symbol_feed_views_[i];
        // Ownership changes at configure, but the installed feed does not.
        const std::size_t count = slot.present ? slot.size
                                              : data.bars.size;
        f.u(count);
        f.u(feed.columns.size());
        for (const auto& column : feed.columns) f.s(column.name);
    }
    f.u(symbol_facts_.size());
    for (const auto& [key, facts] : symbol_facts_) {
        f.s(key);
        f.s(facts.canonical);
        f.b(facts.valid.has_value());
        if (facts.valid) f.b(*facts.valid);
        f.s(facts.type);
        hash_symbol_metadata(f, facts);
        f.s(facts.timezone);
        f.s(facts.session);
        f.s(facts.currency);
        f.d(facts.mintick);
        if (!std::isnan(facts.pointvalue)) f.d(facts.pointvalue);
        if (!facts.pro_name.empty()) f.s(facts.pro_name);  // only when set: a run without it hashes as before
        if (facts.calendar) {
            f.s("session_calendar");
            f.u(facts.calendar->size());
            for (const auto& [open, close] : *facts.calendar) {
                f.i(open);
                f.i(close);
            }
        }
        if (!facts.others.empty()) {
            f.s("other_fields");
            f.u(facts.others.size());
            for (const auto& [name, text] : facts.others) {
                f.s(name);
                f.s(text);
            }
        }
    }
    const bool inserting = replacement_key && recorded_series_.find(*replacement_key)
        == recorded_series_.end();
    f.u(recorded_series_.size() + (inserting ? 1 : 0));
    const auto fold_series = [&f](const std::string& key, const RecordedSeries& series) {
        f.s(key);
        f.u(series.rows.size());
        for (std::size_t i = 0; i < series.rows.size(); ++i) {
            const RecordedSeriesRow row = series.rows[i];
            f.i(row.open_ms);
            f.d(row.value);
        }
    };
    // Stage a replacement in the same lexical key order as the original map,
    // without publishing it before every provider read and the fold succeed.
    bool emitted = false;
    for (const auto& [key, series] : recorded_series_) {
        if (replacement_key && !emitted && *replacement_key <= key) {
            fold_series(*replacement_key, *replacement);
            emitted = true;
        }
        if (!replacement_key || key != *replacement_key) fold_series(key, series);
    }
    if (replacement_key && !emitted) fold_series(*replacement_key, *replacement);
    if (!chart_pro_name_.empty()) f.s(chart_pro_name_);  // the chart's pro_name, only when set
    return f.h;
}

}  // namespace pineforge

namespace pineforge {

bool source::PineStrategyHost::set_symbol_feed_borrowed(
        const std::string& key, const std::string& timeframe,
        const Bar* bars, const int64_t* close_ms, int n) {
    guard_native_mutation("set_symbol_feed_borrowed");
    const auto refuse = [this](const char* reason, const std::string& why,
                               const char* field = nullptr) {
        RunFailureArgs args{{"reason", reason}};
        if (field) args.emplace_back("field", field);
        note_run_failure(*this, "strategy_set_symbol_feed_borrowed_v1: " + why,
                         RunFailureCode::symbol_feeds_refused, args);
        return false;
    };
    if (run_in_progress(*this)) return refuse("run_in_progress", kRunInProgress);
    if (key.empty()) return refuse("empty_key", "empty symbol key");
    if (listing_in_other_case(key) != key) return refuse("listing_case_duplicate", "'" + key + "' is installed in other case");
    const std::string tf = canonical_symbol_timeframe(timeframe);
    if (tf.empty() || !native_calendar::parse_timeframe(tf))
        return refuse("timeframe_unparsable", "timeframe '" + timeframe + "' does not parse");
    if (n < 0 || (n > 0 && (bars == nullptr || close_ms == nullptr)))
        return refuse("invalid_bars", "invalid bar array");

    const std::size_t count = static_cast<std::size_t>(n);
    NativeInstrumentFeedView view{{bars, count}, close_ms};
    const NativeInstrumentFeedView* slots[] = {&view};
    NativeBarViews views{slots, 1};
    std::vector<NativeInstrumentFeed> judged_feeds(1);
    judged_feeds.front().instrument = key;
    judged_feeds.front().tf = tf;
    const auto judged = validate_native_instrument_feeds(judged_feeds, views);
    if (!judged) {
        return refuse("kernel_refused", "feed refused (NativeRunSpecError "
                      + std::to_string(static_cast<int>(judged.error)) + ", field "
                      + std::to_string(static_cast<int>(judged.field)) + ")",
                      instrument_feed_field_name(judged.field));
    }
    const std::int64_t existing = find_symbol_feed(key, tf);
    const BorrowedFeedSlot replacement{bars, close_ms, count, true};
    if (const std::string why = restore_symbol_feeds_reason(existing, &replacement); !why.empty())
        return refuse("restore_failed", why);
    if (existing >= 0) {
        symbol_feeds_[static_cast<std::size_t>(existing)] = std::move(judged_feeds.front());
    } else {
        symbol_feeds_.reserve(symbol_feeds_.size() + 1);
        prepare_symbol_view();
        symbol_feeds_.push_back(std::move(judged_feeds.front()));
        symbol_feed_views_.push_back(replacement);
    }
    refresh_symbol_data_digest();
    clear_run_failure(*this);
    return true;
}

BacktestEngine::SecurityEvalAmbient source::PineStrategyHost::security_eval_ambient(
        const SecurityEvalState&) const {
    return {true};
}

namespace {

// Which of a request's bars a row falls in. Listed trading dates say so where
// they reach, else the request's aggregator, as when the bars were cut.
class RequestCut {
public:
    RequestCut(const internal::RequestedBar& bar, const std::string& tf,
               const SessionDates& dates, const SymInfo& symbol)
        : aggregator_(bar.aggregator), dates_(dates), symbol_(symbol),
          timeframe_(aggregator_.is_active() && !dates.empty()
                         ? native_calendar::parse_timeframe(tf) : std::nullopt) {}
    // Where a row lies among the openings of the bars: at its stamp, or in the
    // session that this stands for.
    std::int64_t instant(std::int64_t row) const { return aggregator_.input_instant_ms(row); }
    // Rows of one bar share a bucket.
    std::int64_t bucket(std::int64_t row) const {
        const auto period = listed(instant(row));
        return period ? period->open : aggregator_.bucket_open_ms(row);
    }
    // The first row gives the bar its opening: a week opens on its first
    // traded day.
    std::int64_t opening(std::int64_t first_row) const {
        const auto period = listed(instant(first_row));
        return period ? period->open : aggregator_.bar_label_ms(first_row);
    }

private:
    std::optional<SessionPeriod> listed(std::int64_t row) const {
        if (!timeframe_) return std::nullopt;
        return dated_period(dates_, row, *timeframe_, symbol_.timezone, symbol_.session);
    }
    const TimeframeAggregator& aggregator_;
    const SessionDates& dates_;
    const SymInfo& symbol_;
    std::optional<native_calendar::Timeframe> timeframe_;
};

}  // namespace

// One run of ordered rows.
struct source::PineStrategyHost::RequestRows {
    PineScheduler::InputView view;
    const ::pineforge::detail::AuxBars* column = nullptr;

    std::size_t size() const { return column ? column->size() : view.size(); }
    std::int64_t open(std::size_t row) const {
        return column ? column->timestamp(row) : view[row].timestamp;
    }
    // The first row whose opening `reached` accepts; it accepts every later one.
    template<class Reached>
    std::size_t first(const Reached& reached) const {
        std::size_t low = 0, high = size();
        while (low < high) {
            const auto middle = low + (high - low) / 2;
            if (reached(open(middle))) high = middle;
            else low = middle + 1;
        }
        return low;
    }
};

auto source::PineStrategyHost::request_rows(const internal::RequestedBar& bar) const
        -> std::array<RequestRows, 3> {
    std::array<RequestRows, 3> rows;
    auto& [own, finer, input] = rows;
    if (foreign_context_) {
        own.view = calendar_input();
        return rows;
    }
    const auto& tf = bar.timeframe.empty() ? script_tf_ : bar.timeframe;
    const auto* site = bar.sec_id >= 0 ? &pine_security_state(bar.sec_id) : nullptr;
    // One that was made during the run reads such a file where every row of the run is longer (feed_from_file).
    const bool asks_file = site || (!native_security_feeds_.empty()
        && finer_timeframe(tf, reads_feed_beside_chart(tf, false) ? security_input_tf_ : input_tf_));
    if (asks_file) {
        const int feed = requested_feed_index(native_security_feeds_, tf);
        if (feed >= 0) {
            const auto& supplied = native_security_feeds_[static_cast<std::size_t>(feed)].rows();
            own.view = {supplied.data(), supplied.size()};
            if (!site) return rows;
        }
        if (site && (site->uses_native_intrabar_feed() || site->takes_chart_bar())) {
            // The bars of the chart are cut from its rows, never from the feed beside them.
            if (site->takes_chart_bar()) input.view = request_chart(tf).rows;
            return rows;
        }
    }
#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    // A request made while the script runs is cut from the feed beside the chart
    // when it is shorter than the chart's bars or ends inside them, else from the
    // chart's own bars or, where nobody handed them in, from the run's input.
    if (site ? aux_security_feed_enabled() : reads_feed_beside_chart(tf, false)) {
        finer.column = site && site->finer_feed_served ? &aux_security_finer_feed_->rows()
                                                       : &aux_security_bars_;
        // A chart bar without such rows stands in for them, except in a
        // request shorter than the chart's bars.
        if (finer_timeframe(tf, script_tf_)) return rows;
    }
#endif
    input.view = bar.sec_id >= 0 || takes_whole_chart_bars(tf) ? request_chart(tf).rows
                                                               : scheduler_.retained_input();
    return rows;
}

std::optional<std::int64_t> source::PineStrategyHost::requested_open_before(
        const internal::RequestedBar& bar, std::int64_t open_ms, bool counting) const {
    const auto trading_days = scoped_trading_days();
    const auto& tf = bar.timeframe.empty() ? script_tf_ : bar.timeframe;
    const RequestCut cut(bar, tf, symbol_calendar_, syminfo_);
    const auto from = [&](const RequestRows& rows, std::int64_t ms) {
        return rows.first([&](std::int64_t row) { return cut.instant(row) >= ms; });
    };
    const auto first_bar = counting ? std::numeric_limits<std::int64_t>::min() : own_first_bar(bar);
    bool reached = counting;
    auto before = na<std::int64_t>();
    for (const auto& rows : request_rows(bar)) {
        auto row = from(rows, open_ms);
        reached = reached || row < rows.size();
        while (row > 0) {
            const auto last = rows.open(--row);
            const auto first = from(rows, cut.bucket(last));
            const auto open = cut.opening(rows.open(std::min(first, row)));
            if (open >= open_ms) continue;
            if (!outside_request_data(open) && open >= first_bar)
                before = is_na(before) ? open : std::max(before, open);
            break;
        }
    }
    if (!reached) return std::nullopt;
    return before;
}

std::int64_t source::PineStrategyHost::own_first_bar(const internal::RequestedBar& bar) const {
    if (foreign_context_) return foreign_context_->first_bar_ms;
    if (bar.sec_id >= 0) return pine_security_state(bar.sec_id).first_bar_ms;
    const auto* cursor = request_delivery_stack_.empty()
        ? nullptr : request_delivery_stack_.back().runtime_cursor;
    return cursor ? cursor->first_bar_ms : std::numeric_limits<std::int64_t>::min();
}

// Finer bars and those of another symbol can go on behind the chart's last bar.
std::int64_t source::PineStrategyHost::chart_end_ms() const {
    const auto input = scheduler_.retained_input();
    if (input.empty()) return std::numeric_limits<std::int64_t>::min();
    const auto last = input.back().timestamp;
    return std::min(std::max(chart_bar_end(last).value_or(last), last + 1), stated_end_ms());
}

std::int64_t source::PineStrategyHost::stated_end_ms() const {
    pf_selected_window_config_v1 window{};
    return detail::last_chart_open(BacktestEngine::get_syminfo_metadata("series_end_ms"),
        scheduler_.retains_stream() || NativeExecutionConsumer::selected_window_admitted(*this, &window));
}

bool source::PineStrategyHost::behind_last_bars(std::int64_t open, std::int64_t first_bar_ms) const {
    return first_bar_ms != std::numeric_limits<std::int64_t>::min() && open >= stated_end_ms();
}

std::int64_t source::PineStrategyHost::first_of_last_bars(
        const internal::RequestedBar& bar, double count) const {
    constexpr auto all = std::numeric_limits<std::int64_t>::min();
    if (!(count >= 1)) return all;
    std::size_t rows = 0;  // every bar has one at least
    for (const auto& held : request_rows(bar)) rows += held.size();
    if (count >= static_cast<double>(rows)) return all + 1;
    auto open = chart_end_ms();
    for (auto left = static_cast<std::int64_t>(count); left > 0; --left) {
        open = *requested_open_before(bar, open, true);
        if (is_na(open)) return all + 1;
    }
    if (bar.aggregator.calendar_period() < CalendarPeriod::WEEK) return open;
    // An array leaves its bars out by the opening that the calendar gives them. A week or a month
    // can begin with a date without a row: then it lies before the bar's own time.
    const auto trading_days = scoped_trading_days();
    const auto& tf = bar.timeframe.empty() ? script_tf_ : bar.timeframe;
    return std::min(open, RequestCut(bar, tf, symbol_calendar_, syminfo_).bucket(open));
}

std::int64_t source::PineStrategyHost::first_of_last_rows(
        const ForeignSecuritySite& site, double count) const {
    constexpr auto all = std::numeric_limits<std::int64_t>::min();
    if (site.invalid || !(count >= 1)) return all;
    const auto views = NativeExecutionConsumer::bound(*this).bar_views();
    const auto* slot = views.instrument_feed_count ? views.instrument_feeds[site.feed] : nullptr;
    const auto bars = native_instrument_feed_view(installed_symbol_feed(site.feed), slot).bars;
    RequestRows rows;
    rows.view = {bars.data, bars.size};
    const auto end = rows.first([last = chart_end_ms()](std::int64_t open) { return open >= last; });
    return count < static_cast<double>(end) ? rows.open(end - static_cast<std::size_t>(count)) : all + 1;
}

namespace {

// How many bars two requests of one series read, 0 for all of them.
double shared_bars(double one, double other) {
    return one >= 1 && other >= 1 ? std::max(one, other) : 0;
}

}  // namespace

void source::PineStrategyHost::begin_requests_at_last_bars() {
    const auto period = [this](const SecurityEvalState& state) {
        return internal::native_feed_period(state.tf.empty() ? script_tf_ : state.tf);
    };
    for (const auto& state : security_eval_states_) {
        auto& pine = pine_security_state(state.sec_id);
        // The chart's own bars are those that the script runs on (chart_bars_asked_for).
        const bool chart_bars = is_chart_timeframe(state.tf) && !pine.heikinashi && !pine.lower_tf_array_requested;
        auto count = chart_bars ? 0 : pine.bar_limit;
        for (const auto& other : security_eval_states_) {
            const auto& site = pine_security_state(other.sec_id);
            if (count >= 1 && site.heikinashi == pine.heikinashi && period(other) == period(state))
                count = shared_bars(count, site.bar_limit);
        }
        pine.first_bar_ms = first_of_last_bars(
            {*this, state.sec_id, state.tf, state.aggregator, 0, 0}, count);
    }
    for (auto& [sec_id, site] : foreign_security_sites_) {
        auto count = site.bar_limit;
        for (const auto& [other_id, other] : foreign_security_sites_)
            if (!other.invalid && other.feed == site.feed) count = shared_bars(count, other.bar_limit);
        site.first_bar_ms = first_of_last_rows(site, count);
    }
}

std::optional<std::int64_t> source::PineStrategyHost::requested_row_after(
        const internal::RequestedBar& bar) const {
    const auto trading_days = scoped_trading_days();
    const RequestCut cut(bar, session_timeframe(), symbol_calendar_, syminfo_);
    const auto bucket = cut.bucket(bar.open_ms);
    std::optional<std::int64_t> after;
    for (const auto& rows : request_rows(bar)) {
        const auto row = rows.first([&](std::int64_t open) {
            return cut.instant(open) > bar.open_ms && cut.bucket(open) > bucket;
        });
        if (row == rows.size()) continue;
        const auto open = cut.instant(rows.open(row));
        after = after ? std::min(*after, open) : open;
    }
    return after;
}

}  // namespace pineforge

bool pineforge::source::PineStrategyHost::has_native_daily_feed() const {
    return std::any_of(native_security_feeds_.begin(), native_security_feeds_.end(),
        [](const auto& feed) {
            // Every step asks this. A width of a day can also be written in minutes or seconds.
            return feed.seconds == kSecPerDay && !feed.bars.empty()
                && calendar_period_for(feed.tf) == CalendarPeriod::DAY;
        });
}

bool pineforge::source::PineStrategyHost::prices_on_file(const std::string& timeframe) const {
    return official_bars(timeframe)
        || (calendar_period_for(timeframe) >= CalendarPeriod::WEEK && has_native_daily_feed());
}

// ---- the symbol a request writes and the listing it names -------------------

namespace pineforge {
namespace {

// Letter case ignored the same way in every byte: an ASCII capital reads as
// its small letter and every other byte as itself, whatever the C locale.
bool same_ignoring_letter_case(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    const auto fold = [](char c) {
        return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    };
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (fold(a[i]) != fold(b[i])) return false;
    }
    return true;
}

// Whether a listing is installed under exactly this key: its feed or its facts.
bool installed_exactly(const std::vector<NativeInstrumentFeed>& feeds,
                       const std::map<std::string, source::SymbolFacts>& facts,
                       const std::string& key) {
    if (facts.count(key) != 0) return true;
    for (const auto& feed : feeds) {
        if (feed.instrument == key) return true;
    }
    return false;
}

// The listings a spelling without an exchange prefix can name: every installed
// key whose pro_name fact is that key itself and whose ticker is the spelling,
// both with letter case ignored, in key order. A spelling with a prefix meets
// none.
std::vector<std::string> pro_name_listings(
        const std::map<std::string, source::SymbolFacts>& facts, const std::string& written) {
    std::vector<std::string> found;
    if (!source::ticker_id_prefix(written).empty()) return found;
    for (const auto& [key, listing] : facts) {
        if (same_ignoring_letter_case(listing.pro_name, key)
            && same_ignoring_letter_case(source::ticker_id_ticker(key), written)) found.push_back(key);
    }
    return found;
}

// A field of a requested symbol's record that the record keeps as it was
// written; null where it has none.
const std::string* written_field(const source::SymbolFacts* facts, const std::string& name) {
    if (!facts) return nullptr;
    if (name == "pro_name") return &facts->pro_name;
    const auto field = facts->others.find(name);
    return field == facts->others.end() ? nullptr : &field->second;
}

}  // namespace

// The installed key a spelling names when letter case is ignored, the doors'
// test: the exact key first, then the installed key equal to it when letter
// case is ignored. A spelling no key matches comes back as written. The doors
// refuse to install a key this names another listing for
// (listing_case_duplicate), so at most one listing can match.
std::string source::PineStrategyHost::listing_in_other_case(const std::string& key) const {
    if (symbol_facts_.count(key) != 0) return key;
    const auto& feeds = installed_symbol_feeds();
    for (const auto& feed : feeds) {
        if (feed.instrument == key) return key;
    }
    for (const auto& feed : feeds) {
        if (same_ignoring_letter_case(feed.instrument, key)) return feed.instrument;
    }
    for (const auto& listing : symbol_facts_) {
        if (same_ignoring_letter_case(listing.first, key)) return listing.first;
    }
    return key;
}

// The one step from the symbol a script writes to the listing it reads. A
// listing is the key its feed or its facts were installed under. Letter case
// never tells two names apart. In order: (1) the exact installed key; (2) the
// installed key equal to the spelling when letter case is ignored; (3) for a
// spelling without an exchange prefix, the one installed key whose pro_name
// fact is that key itself and whose ticker part is the spelling, so a bare
// ticker reaches its ticker's pro_name listing; (4) otherwise the spelling
// itself, with no fallback to the chart. When (3) meets more than one listing
// it names none: the spelling comes back, and a request site refuses it
// (request_symbol_key). The same step for every site and spelling; it reads
// the installed keys and changes nothing.
std::string source::PineStrategyHost::resolve_symbol_key(const std::string& written) const {
    const std::string named = listing_in_other_case(written);
    if (named != written || installed_exactly(installed_symbol_feeds(), symbol_facts_, written)) return named;
    const auto listings = pro_name_listings(symbol_facts_, written);
    return listings.size() == 1 ? listings.front() : written;
}

// A request site's listing: the step above, and a spelling whose ticker more
// than one installed listing names as its pro_name listing fails here, before
// the run reads a bar (symbol_feeds_refused, pro_name_listing_duplicate). No
// listing is picked by the order it was installed in; each can still be
// requested by its full id.
std::string source::PineStrategyHost::request_symbol_key(const std::string& written) const {
    const std::string named = resolve_symbol_key(written);
    if (named != written || installed_exactly(installed_symbol_feeds(), symbol_facts_, written)) return named;
    const auto listings = pro_name_listings(symbol_facts_, written);
    if (listings.size() > 1) {
        throw coded<std::runtime_error>(
            RunFailureCode::symbol_feeds_refused, {{"reason", "pro_name_listing_duplicate"}},
            "request.security: symbol '" + written + "' is the ticker of "
            + std::to_string(listings.size()) + " installed pro_name listings ('"
            + listings[0] + "', '" + listings[1] + "'); request one by its full id");
    }
    return named;
}

// True when the chart does not name its ticker's pro_name listing (today's
// reading) or names itself (the chart's pro_name equals its syminfo
// tickerid): a bare ticker of the chart then reads the chart's own series.
// False when the chart is another listing of its ticker: the bare ticker then
// reads the pro_name listing's series through the request path. The answer is
// the chart's wherever it is asked: while a request's payload runs, syminfo_
// is the requested symbol's and the chart's own waits in the site
// (run_foreign_site_bar), as the chart's currency is read for a conversion.
bool source::PineStrategyHost::chart_reads_bare_ticker() const {
    return chart_pro_name_.empty() || same_ignoring_letter_case(chart_pro_name_, chart_syminfo().tickerid);
}

bool source::PineStrategyHost::names_chart_symbol(const std::string& written) const {
    if (written.empty()) return true;
    const SymInfo& chart = chart_syminfo();
    const auto facts = symbol_facts_.find(resolve_symbol_key(written));
    if (facts != symbol_facts_.end() && !facts->second.canonical.empty())
        return same_ignoring_letter_case(facts->second.canonical, chart.tickerid);
    return same_ignoring_letter_case(written, chart.tickerid)
        || (same_ignoring_letter_case(written, chart.ticker) && chart_reads_bare_ticker());
}

// The chart's pro_name (strategy_set_syminfo_string "pro_name"): the full id
// of the pro_name listing of the chart's ticker. Held here beside the request
// data, not in SymInfo, and folded with that data's digest only when set, so a
// host that never sets it hashes as before. Every other key is a text for the
// script alone, apart from the settings of earlier versions.
bool source::PineStrategyHost::set_host_symbol_string(const std::string& key,
                                                      const std::string& value) {
    if (key != "pro_name") {
        refuse_old_setting(key);
        write_setting("symbol_text", [this](const std::string& name, const std::string& text) {
            chart_texts_[name] = text;
        }, key, value);
        return true;
    }
    return write_setting("host_symbol_string", [this](const std::string& next) {
        // The digest reads the feeds' sizes: a lent store gets its bytes back first.
        if (!restore_symbol_feeds_reason().empty()) return false;
        chart_pro_name_ = next;
        refresh_symbol_data_digest();
        return true;
    }, value);
}

std::string source::PineStrategyHost::get_syminfo_text(const std::string& key) const {
    if (foreign_context_) {
        if (const auto* text = written_field(foreign_context_->facts, key)) return *text;
    } else {
        if (key == "pro_name") return chart_pro_name_;
        if (const auto text = chart_texts_.find(key); text != chart_texts_.end()) return text->second;
    }
    return BacktestEngine::get_syminfo_text(key);
}

double source::PineStrategyHost::get_syminfo_metadata(const std::string& key) const {
    if (!foreign_context_) return BacktestEngine::get_syminfo_metadata(key);
    double number = 0;
    const auto* text = written_field(foreign_context_->facts, key);
    return text && parse_fact_number(*text, number) ? number : na<double>();
}

}  // namespace pineforge
