#pragma once

#include <pineforge/cache_policy.hpp>
#include <pineforge/detail/store_memory.hpp>
#include <pineforge/detail/scratch_array.hpp>
#include <pineforge/detail/scratch_arena.hpp>
#include <pineforge/detail/ta_lookback.hpp>
#include <pineforge/execution_consumer.hpp>
#include <pineforge/native_host.hpp>
#include <pineforge/native_order_link.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/native_bar_views.hpp>
#include <pineforge/metrics_stream.hpp>
#include <pineforge/map_capacity.hpp>
#include "native_calendar_memo.hpp"
#include "native_selected_epoch.hpp"
#include "presentation_capture_window.hpp"
#include "runtime_ambient.hpp"
#include "run_cache_diagnostics.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <deque>
#include <exception>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>
#include "report_scratch.hpp"
#include "report_trade_rows.hpp"
#include "room.hpp"
#include "row_store.hpp"
namespace pineforge::report { struct LiveReportPatch; }
namespace pineforge::detail { struct MapStoreHolder; struct MemoryRun; struct MemoryParts; struct ReportDigest; }

namespace pineforge::detail {
class MemoryPlan {
public:
    StoreMemory::Limits limits{};
    TradeCachePolicy trade;
    CacheDefaults::NativeWindows native;
    CacheDefaults::LinkWindows link;
    ScriptCachePolicy script;
    std::size_t pages = CacheDefaults::default_spill_bytes;
    std::size_t rows = StoreMemory::row_shares * 64 * 1024, total = 0, above_minimum = 0, unused = 0;
};

// The host keeps its independent C++ settings across descriptor resets.
struct PendingWindows : CacheDefaults::LinkWindows {
    std::unique_ptr<MemoryPlan> plan;
    CacheDefaults::NativeWindows independent;
    std::array<bool, 64> named{}; // the kinds of the cache descriptor in force
};
} // namespace pineforge::detail

namespace pineforge::native_order {
// Only an amount stated in the order is independent of the sizing quote.
inline bool has_explicit_units(const OrderIntent& intent) noexcept {
    const auto* reduce = std::get_if<Reduce>(&intent);
    return std::holds_alternative<Transact>(intent) || std::holds_alternative<ReverseTo>(intent)
        || (reduce && std::holds_alternative<ExplicitUnits>(reduce->size));
}
}

namespace pineforge {
inline namespace engine_script_run_v23 {
class LiveReportAccumulator;
// Lookup state a host derives from its own bookkeeping and cannot keep in its
// own object -- a generated script's ABI fixes that object's layout -- parked
// with the consumer that serves the host. The consumer owns
// it for the host, drops it at every run begin, so it never outlives the run
// it was built over, and never reads it: nothing in it is hashed, recorded or
// otherwise observable, and the host verifies whatever it reads back.
class NativeHostCache {
public:
    NativeHostCache() = default;
    // `kind` names the host's cache type, so the host recognizes its own
    // cache with one comparison instead of a dynamic_cast (the per-pump state cache: it
    // reads one every bar). Any address the host owns will do; the consumer
    // never reads it.
    explicit NativeHostCache(const void* kind) noexcept : kind_(kind) {}
    NativeHostCache(const NativeHostCache&) = delete;
    NativeHostCache& operator=(const NativeHostCache&) = delete;
    virtual ~NativeHostCache() = default;
    const void* kind() const noexcept { return kind_; }

private:
    const void* kind_ = nullptr;
};
// Opaque run state a host cannot rebuild by scanning, parked with the consumer
// that serves it. Unlike NativeHostCache, which only shortcuts a scan the host
// can repeat, the slot is mandatory: no switch, no fallback, and the host
// allocates before it adopts, so an allocation failure surfaces in the host and
// never silently drops the state. The consumer owns it through an ordinary
// unique_ptr (no callback), drops it at every admitted run begin, and never
// reads, hashes or records it: a host whose state is trading state folds it
// itself.
class NativeHostState {
public:
    // `kind` names the host's state type, so the host recognizes its own state
    // with one comparison instead of a dynamic_cast. Any address the host owns
    // will do; the consumer never reads it.
    explicit NativeHostState(const void* kind) noexcept : kind_(kind) {}
    NativeHostState(const NativeHostState&) = delete;
    NativeHostState& operator=(const NativeHostState&) = delete;
    NativeHostState(NativeHostState&&) = delete;
    NativeHostState& operator=(NativeHostState&&) = delete;
    virtual ~NativeHostState() noexcept = default;
    const void* kind() const noexcept { return kind_; }

private:
    const void* kind_;
};
// The journal window's stress switch (NativeExecutionConsumer::
// set_retire_every_point): a build compiled with
// -DPINEFORGE_STRESS_RETIRE_EVERY_POINT starts every consumer with it on, so a
// harness that cannot reach the consumer -- the corpus, the kernel battery --
// runs every Window run retiring at every driver point. Off in every shipped
// build.
#ifdef PINEFORGE_STRESS_RETIRE_EVERY_POINT
inline constexpr bool kRetireEveryPointDefault = true;
#else
inline constexpr bool kRetireEveryPointDefault = false;
#endif

class NativeExecutionConsumer final : public IExecutionConsumer {
    friend class ::pineforge::NativeOrderLink;
    // Declared first so embedded cache registrations detach before this sink
    // dies. Its destructor also detaches the engine's longer-lived ledger.
    detail::RunCacheDiagnostics run_cache_diagnostics_;
    // Observational run notices only: never execution inputs or hash state.
    bool run_warnings_unavailable_ = false;
    // Creation-time run policy, captured before the derived host constructs
    // script state. A run reset never adopts another host's thread default.
    const std::unique_ptr<detail::ListLimits> list_limits_{new detail::ListLimits(detail::newborn_list_limits())};
public:
    static int report_cache_stats(const NativeStrategyHost& engine,
                                  std::uint64_t* resident_bytes,
                                  std::uint64_t* allocation_bypass_count) noexcept;

    // The digests the spec fold takes of the run spec's three bar arrays
    // (intrabar path, declared series, auxiliary feed). See spec_bar_digests_.
    struct SpecBarDigests {
        std::uint64_t intrabar = 0;
        std::uint64_t subscriptions = 0;
        std::uint64_t auxiliary = 0;
        std::uint64_t instruments = 0;
    };

    void refuse_source_mutation(const char* operation) override;
    bool stage_account_currency_fx_series(const std::vector<std::int64_t>& timestamps,
                                          const std::vector<double>& rates) override;
    // Whether that setter holds a series, as opposed to rates the host itself worked out.
    bool caller_rate_series() const noexcept { return staged_ingress_fx_; }
    // Which moment's rate a price takes is a setting of the run: its own, or
    // the opening of its chart bar, which then keeps that rate to its end.
    std::int64_t fx_time(const NativeCoordinate& at) const noexcept {
        return fx_time(at.open_ms, at.effective_time_ms);
    }
    std::int64_t fx_time(std::int64_t open_ms, std::int64_t price_ms) const noexcept {
        const auto* spec = spec_ptr();
        return spec && spec->account_fx_at_bar_open ? open_ms : price_ms;
    }

    // The same for a read of the account, at the time it is shown. Where a bar
    // keeps its rate, the incoming callback belongs to its own bucket. Once it
    // returns, the walk and report may still be sealing the previous bucket.
    std::int64_t active_fx_time(std::int64_t presented_ms) const noexcept {
        const auto* spec = spec_ptr();
        if (!spec || !spec->account_fx_at_bar_open) return presented_ms;
        if (called_) return called_->decision.script_interval.open_ms;
        if (script_.has_data && !input_callback_context_) return script_.interval.open_ms;
        if (accepted_input_) return accepted_input_->context.script_interval.open_ms;
        return current_input_open_ ? current_frame_.context().coordinate.open_ms : presented_ms;
    }
    uint64_t continuation_hash() const noexcept override;
    std::uint64_t script_hash(std::uint64_t latch) const noexcept;
    // The last answer of script_hash() is none: an order in the file could not be read back, and
    // rethrow_book_read_failure() says why.
    bool digest_unread() const noexcept;
    uint64_t order_fill_digest(const NativeStrategyHost& engine) const;

    // Installed at run begin by an adapter that owns a chart partition. A
    // period that opens before `first_ms` is no chart bar.
    // Empty leaves all nominal calendar and completion paths unchanged. The host's list of all
    // trading days says when a date is over that the hours leave out.
    void set_script_period_source(std::shared_ptr<TimeframeAggregator::PeriodSource>,
                                  const Bar* bars, std::size_t n, std::int64_t first_ms,
                                  const SessionDates* trading_days = nullptr);
    // Installed there by a host that lists all of its market's trading days. A week or a
    // month made of smaller bars then shows the opening of the first one in it, and holds
    // each of them whole. The host keeps the list for the whole run. A date on it that the usual
    // hours leave out is a day of its own, also on a chart of days (native_calendar::EarlyDay).
    void set_trading_days(const NativeStrategyHost& host, const SessionDates& days, const Bar* bars, std::size_t n);
    // Asked for there by a host without such a list whose requests count a night for the next day
    // part that has rows. Its chart does the same then (native_calendar::held_nights). `symbol` can
    // list more dates than the run was told: those that its rows alone show
    // (TradingCalendarScope::name_shown_dates).
    void join_nights(const SymInfo& symbol, const Bar* bars, std::size_t n);
    // That list, if a day on it begins in the chart's bar before its own. Else null.
    const SessionDates* days_across_bars() const noexcept {
        return active_bar_views_.days_across_bars ? active_bar_views_.trading_days : nullptr;
    }
    // A path preview uses the same daily feed clock as execution.
    using DayLabels = std::vector<std::pair<std::int64_t, std::int64_t>>;
    static DayLabels resolve_day_labels(const NativeStrategyHost& engine,
        const native_calendar::SessionCalendar& calendar, const native_calendar::Timeframe& timeframe,
        const Bar* input, int count);
    static DayLabels resolve_day_labels(const native_calendar::SessionCalendar& calendar,
        const SessionCorrections& own_hours, const native_calendar::Timeframe& timeframe,
        const Bar* input, int count,
        std::size_t days, const std::function<std::int64_t(std::size_t)>& stamp);
    // The chart bars of these inputs that open with a later day than their period
    // (native_calendar::first_day_open). With `evenings` also those whose first day begins on a
    // later evening than the hours say, by the first input (native_calendar::evening_by_row).
    static DayLabels first_day_labels(const native_calendar::SessionCalendar& calendar,
        const native_calendar::Timeframe& input_tf, const native_calendar::Timeframe& chart,
        const SymInfo* symbol, const Bar* input, int count, native_calendar::SessionDayMemo& memo,
        const SessionDates* trading_days = nullptr, bool evenings = false);
    // One table of them all: the chart's own bars lead, then the daily feed, then
    // `joined`, the first_day_labels. A bar belongs to the range in which it opens
    // by the calendar and by `joined`. An own bar or a stamp of the feed on the
    // other side of a bound would move it, so that one is left out. `range` can be null.
    static DayLabels merge_day_labels(const DayLabels& own, const DayLabels& feed,
        const DayLabels& joined, const pf_selected_window_config_v1* range);
    static std::int64_t chart_label(const DayLabels& labels, std::int64_t open);
    // The labels of this run's chart bars. Weeks and months have them before the
    // host's begin, days only after it: it can still hand in the feed that dates them.
    DayLabels run_day_labels(const BacktestEngine& engine, const Bar* input, int count) const;
    // The source and a daily request can label the same calendar
    // interval differently. Keep their clocks independent.
    void stage_chart_labels(DayLabels labels, std::vector<Bar> chart_only = {}) {
        pending_bar_views_.chart_labels = std::move(labels);
        pending_bar_views_.chart_only = std::move(chart_only);
    }
    // How many chart bars without input run.
    std::size_t chart_only_bars() const noexcept { return active_bar_views_.chart_only.size(); }
    // When the first of them behind `time` opens.
    std::optional<std::int64_t> chart_only_after(std::int64_t time) const {
        const auto& bars = active_bar_views_.chart_only;
        const auto bar = std::upper_bound(bars.begin(), bars.end(), time,
            [](std::int64_t at, const Bar& later) { return at < later.timestamp; });
        if (bar == bars.end()) return std::nullopt;
        return bar->timestamp;
    }
    // When the last of them before `time` opens.
    std::optional<std::int64_t> chart_only_before(std::int64_t time) const {
        const auto& bars = active_bar_views_.chart_only;
        const auto bar = std::lower_bound(bars.begin(), bars.end(), time,
            [](const Bar& earlier, std::int64_t at) { return earlier.timestamp < at; });
        if (bar == bars.begin()) return std::nullopt;
        return (bar - 1)->timestamp;
    }
    std::int64_t chart_open_for(std::int64_t script_open) const;
    // The opening by which the requests read that bar: the stamp of the chart's own one. Where a
    // range leaves that out (merge_day_labels), the bar opens for them by the calendar, too.
    std::int64_t request_open_for(std::int64_t script_open) const;
    // Whether trading is left in the chart bar of a batch's last input, behind
    // that input (script_trading_ends). Such a bar is not calculated.
    bool script_tail_open(std::int64_t final_input_ms) const;
    // The symbol whose days off and short days can end a chart bar, or null.
    const SymInfo* listed_symbol() const noexcept {
        return downcast_host_ ? &downcast_host_->syminfo_ : nullptr;
    }
    // Calculate that bar all the same (NativeRunSpec::calculate_unfinished_period).
    // A host can ask for it at the begin of its run as well, when it knows that
    // the bar is over: it holds the whole bar or a later input, or a dated
    // schedule closes earlier than the repeating calendar.
    bool include_batch_script_tail(std::int64_t final_input_ms);
    // Run-begin opt-in: the batch takes only the first inputs that it was handed.
    void end_batch_after(std::size_t inputs) noexcept { batch_inputs_ = static_cast<int>(inputs); }
    // For a provider whose rows can come with other stamps than openings, from within its
    // prepare_native_begin. Where the run joins rows of days, weeks or months into longer bars, it
    // reads each one at the opening of the session that its stamp stands for (internal::dated_rows),
    // and so it does with the later rows of a stream. Where it joins shorter rows into such bars, it
    // reads those alone that the hours hold (internal::rows_in_hours, with its `closing_prints`).
    // Gives the rows that the run reads, and their number. A row that is a chart bar of its own stays
    // as it is.
    // Ahead of all this, on every chart: hours can go on for a moment behind their close (last_moment).
    // What trades there belongs to the bar before it on every timeframe, and so a live run takes it. A
    // row within the day that opens there joins the row of that bar (native_calendar::rows_behind_close).
    // `finer` are the finer bars that the provider holds beside its days, weeks or months, if there are any. Their
    // prices tell whether these end at their stamps where the stamps can't (internal::row_stamps).
    // `chart` are the bars of the chart itself that came in beside the rows, if they last longer than a day. Where the
    // chart counts its days, each one begins with its first day, whatever stamp it has (internal::visit_first_days).
    // So where that day opens ahead of the stamp, the bar gets this opening here. But the hours alone can have it on
    // an evening further ahead, as that of a Monday on Friday's. Then the stamp stays, and the run reads the row of
    // that day there. A week or a month with the stamp of a row goes to its opening with it.
    // `beside` says whether it holds other bars of the symbol, of any timeframe. They are laid on the chart's, so a
    // chart bar of several days, weeks or months has to begin with its first day then.
    // `official` are the exchange's own days among them, or null. The first one tells where the data begin, if that is
    // inside the first week or month of a file that stamps these at their closes. For the requests it opens there.
    // `longer` are weeks or months that it holds beside its days. Where no finer bar tells whether these end at their
    // stamps, the prices of the longer ones can (internal::told_by_longer_bars).
    std::pair<const Bar*, int> date_rows(const SymInfo& symbol, const SessionDates& trading_days,
                                         const std::string& input_tf, const std::string& script_tf,
                                         bool closing_prints, const internal::FinerBars& finer = {},
                                         std::vector<Bar>* chart = nullptr, bool beside = false,
                                         const std::vector<Bar>* official = nullptr,
                                         const internal::LongerBars& longer = {});
    // Where the bars of a day or longer that the run reads are stamped, as date_rows has found it once. A run that
    // joins them reads each at its opening, and so do its requests with `rows` where rows_for_requests has given
    // them. Empty where nobody has asked.
    std::optional<internal::RowStamps> read_row_stamps(const Bar* rows = nullptr) const noexcept {
        const bool opened = rows && std::any_of(request_rows_.begin(), request_rows_.end(),
            [rows](const RequestRows& read) { return !read.rows.empty() && read.rows.data() == rows; });
        if (opened || dated_unit_ != CalendarPeriod::NONE) return internal::RowStamps::plain;
        return row_stamps_;
    }
    // Whether they came in with the end of each bar for its stamp and are read at their openings, by the run or by its
    // requests. Not where the stamps can be the closes in front of the bars just as well (date_rows).
    bool rows_end_at_stamps() const noexcept {
        return row_stamps_ == internal::RowStamps::own_close
            && (own_unit_ != CalendarPeriod::NONE || dated_unit_ != CalendarPeriod::NONE);
    }
    // Whether each of them is a bar of several days, weeks or months with other bars of the symbol beside it. For the
    // requests it opens behind the stamp of the bar in front of it then (internal::several_for_requests), and its own
    // stamp alone tells where it ends.
    bool several_end_at_stamps() const noexcept { return own_count_ > 1 && rows_end_at_stamps(); }
    // Whether a run that joins such bars has moved some to their openings, as from midnight. The hours or the lists
    // tell these openings then, and not the file.
    bool rows_moved_to_openings() const noexcept { return !dated_rows_.empty(); }
    // Whether these are days that came with dates for stamps, as with midnights. Each lies on the opening of its date
    // now, a Sunday's evening a whole day ahead of its session (internal::TradingPeriod::with_next_session).
    bool days_laid_by_date() const noexcept {
        return rows_moved_to_openings() && dated_unit_ == CalendarPeriod::DAY
            && row_stamps_ == internal::RowStamps::plain;
    }
    // These days as they came, of a run that is loaded all those of its history. Else none. For the begin alone: later
    // they can be gone.
    std::vector<Bar> days_by_date() const {
        if (!days_laid_by_date()) return {};
        const auto& came = request_rows_.front();
        const auto rows = load_bars_ ? rows_so_far() : std::pair<const Bar*, std::size_t>(came.from, came.count);
        return {rows.first, rows.first + rows.second};
    }
    // Such bars can end at their stamps, and one of them ahead of the close that its day has by the hours. Then the day
    // has closed early, also if nobody has told the run. Gives that stamp for a time behind it, up to the usual close.
    std::optional<std::int64_t> untold_close(std::int64_t until) const noexcept {
        const auto day = std::lower_bound(untold_closes_.begin(), untold_closes_.end(), until,
            [](const auto& one, std::int64_t ms) { return one.second < ms; });
        return day != untold_closes_.end() && day->first < until ? std::optional(day->first) : std::nullopt;
    }
    // The days of a file of last closes, without a list of all trading days: those that the finer bars beside it show,
    // or the file itself. A date between two of them is off, also if nobody has told the run. Null where neither does.
    const SessionDates* shown_days() const noexcept { return shown_days_.empty() ? nullptr : &shown_days_; }
    // Whether the bars are stamped where a session closes, or behind that, and no price of other bars confirms that
    // each ends there. The stamp can be the last close in front of its bar, or lie behind that one, just as well then.
    bool closes_in_question() const noexcept { return closes_in_question_ != InQuestion::nothing; }
    // Whether they lie behind the closes, with a night ahead of the next day, and the list of all trading days tells
    // nothing either (internal::told_by_listed_days).
    bool behind_closes_in_question() const noexcept { return closes_in_question_ == InQuestion::behind_closes; }
    // Whether these are a few days that the run reads from the openings behind their stamps, although each can end at
    // its stamp just as well (internal::closes_say_nothing).
    bool ends_untold() const noexcept {
        return closes_in_question() && row_stamps_ == internal::RowStamps::plain;
    }
    // Where the rows are chart bars of a day or longer themselves, they stay as they are for the script and the
    // orders. Its requests read them from the opening of their trading on (internal::rows_for_requests), and so the
    // ones that are made while the script runs. Gives `rows` back where none of them has another stamp then, as in
    // every other run. The answer stands until the next begin.
    const Bar* rows_for_requests(const SymInfo& symbol, const Bar* rows, std::size_t count) const;
    // The same for the stamp of one row, also of a live one.
    std::int64_t opening_for_requests(const SymInfo& symbol, std::int64_t stamp) const;
    // The rows from which rows_for_requests has made these, with the stamps of their file. Null for any others. For the
    // begin alone: later they can be gone.
    const Bar* rows_before_openings(const Bar* rows) const noexcept {
        const auto read = std::find_if(request_rows_.begin(), request_rows_.end(),
            [rows](const RequestRows& held) { return !held.rows.empty() && held.rows.data() == rows; });
        return read != request_rows_.end() ? read->from : nullptr;
    }
    // The same for any rows of the begin: also for those from which the run joins its chart, where date_rows has moved
    // some. Rows that haven't moved are these themselves.
    const Bar* rows_as_they_came(const Bar* rows) const noexcept {
        if (!dated_rows_.empty() && rows == dated_rows_.data()) return request_rows_.back().from;
        const Bar* const from = rows_before_openings(rows);
        return from ? from : rows;
    }
    // The rows that the begin has so far, or the whole history of a run that is loaded.
    std::pair<const Bar*, std::size_t> rows_so_far() const noexcept;
    // How many rows of its history the run has left out there, because they lie outside the hours.
    std::size_t rows_left_out() const noexcept { return left_out_; }
    // Read-only chart population over the admitted native intervals. Counts
    // lazy boundary seals and a final natural close or opted-in batch tail,
    // independently of the request-completion preview.
    std::optional<std::size_t> batch_script_population(const Bar*, std::size_t) const;
    // When the trading of a chart bar is over that ends with a date which the usual hours leave out,
    // such as a Saturday (native_calendar::EarlyDay). Nothing for every other bar.
    std::optional<std::int64_t> left_out_close(const native_calendar::NativeInterval& bar) const;
    // The same for a chart bar of one day, week or month that shows this time.
    std::optional<std::int64_t> left_out_close(std::int64_t bar_ms) const;
    // How many chart bars are over with these inputs of a live run's history, where one ends so.
    // Nothing where none does.
    std::optional<std::size_t> bars_over_with_left_out(const Bar* bars, std::size_t n) const;
    // The opening of the last chart bar over these inputs that is calculated.
    // The bar that a stream still builds is calculated later, so it counts.
    std::optional<std::int64_t> last_script_open(const Bar*, std::size_t) const;
    std::optional<native_calendar::NativeInterval> script_period_interval(
            std::int64_t stamp) const {
        return script_period_.source ? script_interval_at(stamp) : std::nullopt;
    }
    // The configured calendar span, including a known timeframe whose
    // execution uses raw passthrough labels. Does not change that partition.
    std::optional<native_calendar::NativeInterval> script_calendar_interval(
        std::int64_t stamp) const;
    // Where the first bar behind `at` opens that the rows or the lists have open ahead of the
    // usual hours (early_days_). None in most runs.
    std::optional<std::int64_t> early_opening_behind(std::int64_t at) const {
        const auto later = std::upper_bound(early_days_.begin(), early_days_.end(), at,
            [](std::int64_t ms, const auto& day) { return ms < day.first; });
        return later == early_days_.end() ? std::nullopt : std::optional<std::int64_t>(later->first);
    }
    // The same bar up to its last input. The one that reaches the close of a date's own hours, or of
    // a part of the hours behind which a new grid begins, also holds what comes in its cell behind
    // that close.
    std::optional<native_calendar::NativeInterval> script_inputs(std::int64_t stamp) const;
    // Whether the period of the chart that opens then is one of its bars. Where the chart counts its days, one that
    // opened ahead of the run's rows isn't.
    bool has_chart_bar(std::int64_t open) const noexcept;
    // Whether the chart bar that holds the input at `stamp` still counts for the requested
    // bar there (TimeframeAggregator::takes). `timezone` and `session` are the aggregator's.
    // A caller that has found the input on a day of the list of all trading days says so.
    // One that asks for an input and the next one can hold the time in which nothing is listed
    // (TradingCalendarScope::quiet_around) in `quiet` between the two, empty at first.
    bool chart_bar_counts(const TimeframeAggregator& requested, std::int64_t stamp,
                          const std::string& timezone, const std::string& session,
                          bool on_listed_day = false, internal::KeptAnswers::Stretch* quiet = nullptr) const;
    // The instant by which that list knows an input of `seconds` length. The chart bar that reaches the close of a
    // listed day can hold inputs behind it, and they count with the day's last instant. So does the print at a close.
    // The chart bar in which a listed day opens can hold inputs ahead of it, and for a requested day, week or month
    // they count with its opening.
    std::int64_t listed_instant(const TimeframeAggregator& requested, std::int64_t stamp, std::int64_t seconds,
                                const std::string& timezone, const std::string& session) const;
    // Where the chart bar opens that holds such an input. One as long as the chart's bars is one
    // itself, also where it stands beside the grid of the hours.
    std::int64_t chart_bar_opening(std::int64_t stamp, std::int64_t seconds) const;
    // In a live run a bar of the chart can end with a date that the hours leave out, such as a Saturday:
    // its hours of its own say so, or for a day its rows alone (native_calendar::note_early_day). A
    // request of the chart's own day, week or month takes `row` with this bar then, and with the bar
    // behind it. Nothing for every other row and request. `next` is the next row, where that is known.
    std::optional<AggregatedBar> request_beside_left_out(TimeframeAggregator& requested, const Bar& row,
                                                         const std::string& timeframe,
                                                         std::optional<std::int64_t> next) const;
    // The bar with which such a request takes a row at `ms`.
    std::optional<native_calendar::NativeInterval> requested_bar_beside_left_out(
        const TimeframeAggregator& requested, const std::string& timeframe, std::int64_t ms) const;
    // The stamp of the closing print that the feed of a live run has promised, where the chart bar
    // that holds the input at `stamp` still waits for it behind that one.
    std::optional<std::int64_t> closing_print_due(const NativeStrategyHost& engine, std::int64_t stamp) const;
    // Whether the input at `ms` is the print at the close `close` of a day, for the engine's own
    // series of the NativeStrategyHost `engine` (TradingCalendarScope::AskPrint). The inputs of a
    // batch tell it. A live run knows only whether its feed sends such prints.
    static bool print_at(const void* engine, std::int64_t close, std::int64_t ms);
    // The last input before `ms`, for the same series (TradingCalendarScope::AskRow). A live run has none
    // of its rows, and says that there is one right before.
    static std::int64_t row_before(const void* engine, std::int64_t ms);
    // The interval of an input, before the run has accepted any.
    std::optional<native_calendar::NativeInterval> input_calendar_interval(
            std::int64_t stamp) const {
        return input_interval_at(stamp);
    }
    // Whether `ms` lies in the moment for which the hours go on behind their close, and what trades
    // then belongs to an input that has opened before it.
    bool extends_input(std::int64_t ms) const {
        if (!native_calendar::in_extension(calendar_, ms, calendar_memo_)) return false;
        const auto input = native_calendar::interval_containing(calendar_, input_tf_, ms, calendar_memo_);
        return input && input->open_ms < ms;
    }
    // When the next input opens behind the one that holds `ms`: `usual`, by the usual hours alone, or before
    // that where a date with hours of its own comes first. The row of such a date can also hold `usual`, as
    // that of a Monday does that begins with a Friday off. Then the next one opens behind it.
    std::int64_t next_opening(std::int64_t ms, std::int64_t usual) const {
        const auto input = native_calendar::interval_containing(calendar_, input_tf_, ms, calendar_memo_);
        if (!input || input->next_input_open_ms <= ms) return usual;
        const bool inside = input->open_ms <= usual && usual < input->last_traded_close_ms;
        return inside ? input->next_input_open_ms : std::min(input->next_input_open_ms, usual);
    }
    // `slot` is that of the row at `stamp`: the same, ended where the row itself ends.
    native_calendar::NativeInterval ended_with_row(const native_calendar::NativeInterval& slot,
                                                   std::int64_t stamp) const {
        return native_calendar::ended_with_row(slot, stamp, input_tf_, calendar_, listed_symbol(),
                                               active_bar_views_.trading_days, calendar_memo_);
    }
    // Day edges a clipped opening bar shares with the bar after it.
    native_calendar::ClippedDayEdges script_clipped_day_edges(std::int64_t stamp) const {
        return native_calendar::clipped_day_edges(calendar_, script_tf_, stamp, calendar_memo_);
    }
    // Only accepted CONFIRMED input supplies a completion horizon. A tick
    // callback cannot turn its still-open slot into a completed observation.
    std::optional<native_calendar::NativeInterval> accepted_input_interval(
        std::int64_t stamp) const {
        const auto* latest = accepted_input_
            ? &accepted_input_->context.input_interval
            : last_accepted_input_ ? &*last_accepted_input_ : nullptr;
        if (latest && ((accepted_input_ && stamp == accepted_input_->stamp)
                       || native_confirmed_bar_label_admitted(*latest, stamp)))
            return completion_input_interval(*latest);
        if (!latest || stamp > latest->open_ms) return std::nullopt;
        const auto interval = input_interval_at(stamp);
        return interval ? completion_input_interval(*interval) : std::nullopt;
    }
    std::optional<native_calendar::NativeInterval> accepted_completion_interval() const {
        const auto* latest = accepted_input_
            ? &accepted_input_->context.input_interval
            : last_accepted_input_ ? &*last_accepted_input_ : nullptr;
        return latest ? completion_input_interval(*latest) : std::nullopt;
    }

    template<class Dispatch>
    auto with_run_scopes(NativeStrategyHost& engine, NativeFailureOperation operation,
                         Dispatch dispatch, int bars = 0) -> decltype(dispatch());
    void run_simple(NativeStrategyHost& engine, const Bar* bars, int n) override;
    void run_tf(NativeStrategyHost& engine,
                const Bar* input_bars, int n_input,
                const std::string& input_tf,
                const std::string& script_tf,
                int bar_magnifier,
                int magnifier_samples,
                MagnifierDistribution magnifier_dist) override;
    void run_rich(NativeStrategyHost& engine,
                  const Bar* input_bars, int n_input,
                  const std::string& input_tf,
                  const std::string& script_tf,
                  const std::unordered_map<std::string, std::string>& inputs,
                  const SymInfo& syminfo,
                  const void* overrides,
                  int bar_magnifier,
                  int magnifier_samples,
                  MagnifierDistribution magnifier_dist) override;

    bool stream_begin(NativeStrategyHost& engine,
                      const Bar* warmup_bars, int n_warmup,
                      const std::string& input_tf,
                      const std::string& script_tf) override;
    bool stream_push_bar(NativeStrategyHost& engine, const Bar& bar) override;
    bool stream_push_tick(NativeStrategyHost& engine, const TradeTick& tick) override;
    bool stream_push_calculation(NativeStrategyHost& engine, double price, int64_t timestamp_ms);
    bool stream_push_ticks(NativeStrategyHost& engine, const TradeTick* ticks, int n) override;
    bool stream_push_c_ticks(NativeStrategyHost&, const pf_trade_tick_t*, int);
    bool stream_advance_time(NativeStrategyHost& engine, int64_t timestamp_ms) override;
    bool stream_end(NativeStrategyHost& engine, bool finalize_partial_input_bar) override;
    std::string save_run(const BacktestEngine& engine, save::FileWriter* file) override;
    std::string load_run(BacktestEngine& engine, const Bar* history, int n, const std::string& input_tf,
                         const std::string& script_tf, save::FileReader& file) override;
    // Does the work with the memory and the clocks of the run in force, as an input finds them.
    void within_run(BacktestEngine& engine, const std::function<void()>& work);

    NativeSetupResult configure(NativeStrategyHost& engine, const NativeRunSpec& spec);
    // The same configure on a spec the caller gives up: it is judged in
    // place and moved into Ready only when Applied, so nothing is copied and
    // a refusal leaves the caller its own (normalized) object.
    NativeSetupResult configure(NativeStrategyHost& engine, NativeRunSpec&& spec);
    NativeSetupResult configure_shared(NativeStrategyHost& engine, std::shared_ptr<NativeRunSpec> spec);
    NativeFxCurveSetupResult configure_fx_curve(const NativeFxCurve& curve);
    NativeFxCurveSetupResult configure_fx_pairs(const std::int64_t*, std::size_t, const double*, std::size_t);
    // One named result, so the view is built in the caller's slot.
    NativeStateView view() const {
        NativeStateView v;
        v.consumed_high_water = consumed_high_water_;
        v.decision_floor_ms = decision_floor();
        // running_spec_ is non-null exactly while state_ holds NativeRunning
        // (see cache_running_policy), whose spec it points at: the view the
        // lifecycle probe builds for that alternative, without walking the
        // variant first.
        if (running_spec_) {
            v.kind = NativeLifecycleKind::Running;
            v.spec = running_spec_;
            v.phase = std::get_if<NativeRunning>(&state_)->phase;
        } else {
            probe_lifecycle(v);
        }
        return v;
    }
    void probe_lifecycle(NativeStateView& v) const;
    // The running run's chart timeframe as it was read at the configuration;
    // null outside a run and where none was detected.
    const native_calendar::Timeframe* running_chart_timeframe() const noexcept {
        return running_spec_ && script_tf_.valid() ? &script_tf_ : nullptr;
    }
    // view()'s kind, spec and phase, read in place (the per-pump state cache): the
    // running run's own fields, or the lifecycle probe's answer. A host that
    // needs one field reads it here instead of building the whole view
    // (NativeStrategyHost::native_state, out of line and by value). running()
    // is the branch view() takes.
    bool running() const noexcept { return running_spec_ != nullptr; }
    std::shared_ptr<detail::ScratchRun> scratch_run() const noexcept;
    std::shared_ptr<detail::MapStoreHolder> script_store() const noexcept;
    const CacheDefaults& cache_policy_config() const noexcept { return cache_policy_config_; }
    static void set_row_store_bytes(NativeStrategyHost& engine, std::size_t bytes) {
        bound(engine).attempt_->row_store_bytes = bytes;
    }
    internal::RowStores& row_stores() noexcept { return attempt_->rows; }
    const internal::RowStores& row_stores() const noexcept { return attempt_->rows; }
    // The most points the kernel's curve can get from the batch at hand: one a
    // script bar, where each input is one. Zero where that isn't known.
    std::size_t batch_curve_points() const noexcept {
        const auto* spec = spec_ptr();
        if (!spec || spec->report_policy == NativeReportPolicy::HostRecorded || !pump_bars_ || run_is_stream_
            || pairing_.pairing != native_calendar::TimeframePairing::Passthrough) return 0;
        return static_cast<std::size_t>(pump_n_) + active_bar_views_.chart_only.size();
    }
    bool row_capacity_within_limit(const NativeStrategyHost& engine) const noexcept {
        const auto& r = row_stores();
        return engine.equity_curve_.capacity() <= r.equity.capacity(r.bytes)
            && engine.broker_state_hashes_.capacity() <= r.hashes.capacity(r.bytes)
            && engine.output_open_ms_.capacity() <= r.opens.capacity(r.bytes)
            && engine.output_close_ms_.capacity() <= r.ends.capacity(r.bytes);
    }
    std::pair<std::size_t, std::size_t> placement_row_counts() const noexcept;
    const CacheDefaults& cache_policy_for_run() const noexcept {
        return cache_policy_preparing_ ? attempt_->cache : cache_policy_run_;
    }
    void set_cache_policy_config(const CacheDefaults& policy,
                                 std::unique_ptr<detail::MemoryPlan> plan = {},
                                 const std::array<bool, 64>& named = {}) noexcept {
        auto& native = requests_.instance_->configured;
        if (link_config_->plan) native = link_config_->independent;
        if (plan) link_config_->independent = std::exchange(native, plan->native);
        link_config_->plan = std::move(plan);
        link_config_->named = named;
        cache_policy_config_ = policy;
    }
    // The windows that the host has set itself. With one limit for all stores a run has its shares in their place.
    const CacheDefaults::NativeWindows& own_windows() const noexcept {
        return link_config_->plan ? link_config_->independent : requests_.instance_->configured;
    }

    const TradeCachePolicy& trade_cache_policy_for_run() const noexcept {
        return cache_policy_preparing_ ? attempt_->trade : trade_cache_run_;
    }
    void set_trade_cache_policy_config(const TradeCachePolicy& policy) noexcept {
        trade_cache_config_ = policy;
    }
    const CacheDefaults::LinkWindows& link_windows() const noexcept {
        return cache_policy_preparing_ ? attempt_->link : *link_run_;
    }
    void set_link_windows(const CacheDefaults::LinkWindows& windows) noexcept {
        static_cast<CacheDefaults::LinkWindows&>(*link_config_) = windows;
    }
    const ScratchIoPolicy& scratch_io_policy_config() const noexcept {
        return scratch_io_policy_config_;
    }
    const ScratchIoPolicy& scratch_io_policy_for_run() const noexcept {
        return cache_policy_preparing_ ? scratch_io_policy_attempt_ : scratch_io_policy_run_;
    }
    void set_scratch_io_policy_config(const ScratchIoPolicy& policy) noexcept {
        scratch_io_policy_config_ = policy;
    }
    bool scratch_policy_setter_busy() const noexcept {
        return preparing_begin_ || cache_policy_preparing_ || in_callback_
            || processing_input_ || in_attempt_call_ || running();
    }
    // Whether the configured spec's script bars are buckets gathered from its
    // input under the resolved pairing (native_aggregates_input_bars).
    bool aggregates_input() const noexcept {
        return native_calendar::pairing_aggregates(pairing_);
    }
    // Whether the run makes its script bars from the input at all. Rows that
    // cross the bounds of those bars count here too.
    bool joins_input() const noexcept {
        return aggregates_input()
            || pairing_.pairing == native_calendar::TimeframePairing::IndivisibleFixed;
    }
    NativeLifecycleKind state_kind() const {
        return running_spec_ ? NativeLifecycleKind::Running : view().kind;
    }
    const NativeRunSpec* state_spec() const {
        return running_spec_ ? running_spec_ : view().spec;
    }
    NativeRunPhase state_phase() const {
        return running_spec_ ? std::get_if<NativeRunning>(&state_)->phase : view().phase;
    }
    // The leg order this run walks over `bar`: the declared
    // NativeRunSpec::path_order, and the open-proximity rule under Auto or
    // before a spec is configured. It is the order the confirmed-bar driver
    // walks, and the one a question asked from a host callback is answered
    // in (NativeStrategyHost::declare_opened_lot_entry_bar_mask).
    bool path_high_first(const Bar& bar) const;
    native_order::SubmitResult submit(NativeStrategyHost& engine, const native_order::Request& request);
    native_order::ReplaceResult replace(NativeStrategyHost& engine,
                                        const native_order::RequestHandle& target,
                                        const native_order::Request& request,
                                        native_order::ReplaceOptions options = {});
    native_order::ReplaceResult reprice(NativeStrategyHost& engine,
                                        const native_order::RequestHandle& target, double price);
    native_order::SubmitResult submit_market(NativeStrategyHost& engine,
                                             const native_order::Request& request);
    native_order::ReplaceResult replace_market(NativeStrategyHost& engine,
                                               const native_order::RequestHandle& target,
                                               const native_order::Request& request);
    native_order::CancelResult cancel(NativeStrategyHost& engine,
                                      const native_order::RequestHandle& target);
    std::vector<NativeWorkingRequest> working_requests() const;
    // The rows of what stands in the queue beside the requests, by their numbers.
    void list_others(std::vector<NativeWorkingRequest>& out) const {
        if (orders_) orders_->queue().list(out);
    }
    std::size_t cancel_all(NativeStrategyHost& engine);
    std::size_t cancel_where(NativeStrategyHost& engine, std::string_view text,
                             NativeRequestField field = NativeRequestField::Comment);
    native_order::CohortHandle cohort_open(NativeStrategyHost& engine);
    void cohort_add(NativeStrategyHost& engine, native_order::CohortHandle cohort,
                    native_order::RequestHandle origin);
    void cohort_remove(NativeStrategyHost& engine, native_order::CohortHandle cohort,
                       native_order::RequestHandle origin);
    std::optional<NativeCurrentPointView> current_execution_point() const {
        if (const auto* point = current_point()) return *point;
        return std::nullopt;
    }
    // The point current_execution_point() copies, read in place (the
    // per-pump state cache): the callback's frame, or null. It holds for the callback that
    // asked -- a host's commands and current executions inside one callback
    // leave its frame as it is -- and a caller reads it there.
    const NativeCurrentPointView* current_point() const noexcept {
        if (called_) return called_;
        if (!in_callback_ || !current_frame_ || !std::holds_alternative<NativeRunning>(state_))
            return nullptr;
        return published_point_ ? published_point_ : &current_frame_->point;
    }
    double calculation_price(double chart_price) const noexcept {
        // Only a separate decision (CalculationScope) replaces the chart
        // price. An ordinary calculation publishes the driver's own point.
        return published_point_ && current_frame_ && published_point_ != &current_frame_->point
            ? published_point_->price : chart_price;
    }
    double report_price(const SessionDates& trading_days, double chart_close) const {
        // A print can move the forming bar without another calculation. In a late input it moves
        // none of the chart's (pass_input).
        return has_forming_ && !forms_late(trading_days) ? forming_.close : chart_close;
    }
    // The input bar in progress, or null. It takes a print after the print's callbacks.
    const Bar* forming_input() const noexcept { return has_forming_ ? &forming_ : nullptr; }
    // A calculation can share an execution's callback. Present its decision
    // to host reads and to a trade at once (trades_here()), and leave the
    // driver's frame as it is.
    // It counts as one that the driver makes (native_recalculation_count),
    // unless the driver has counted it already.
    class CalculationScope {
    public:
        CalculationScope(NativeExecutionConsumer& consumer, bool counts)
            : consumer_(consumer), point_(consumer.current_frame_.value().point),
              previous_(consumer.published_point_) {
            point_.decision.coordinate.provenance = NativePriceProvenance::Calculation;
            consumer_.published_point_ = &point_;
            consumer_.recalculations_ += counts;
        }
        ~CalculationScope() { consumer_.published_point_ = previous_; }
        CalculationScope(const CalculationScope&) = delete;
        CalculationScope& operator=(const CalculationScope&) = delete;

    private:
        NativeExecutionConsumer& consumer_;
        NativeCurrentPointView point_;
        const NativeCurrentPointView* previous_;
    };
    // The existing publication points at the calculation only for the
    // duration of its body. An applied-event callback owns a separate frame.
    // That a body begins is no question to the run (Unmoved).
    class CalculationBody {
    public:
        explicit CalculationBody(const NativeStrategyHost& engine)
            : run_(slot(engine)), prior_(run_.published_point_) {
            run_.published_point_ = run_.current_point();
        }
        ~CalculationBody() { run_.published_point_ = prior_; }
        CalculationBody(const CalculationBody&) = delete;
        CalculationBody& operator=(const CalculationBody&) = delete;
    private:
        NativeExecutionConsumer& run_;
        const NativeCurrentPointView* prior_;
    };
    bool in_run_begin() const noexcept { return in_run_begin_; }
    bool calculating() const noexcept {
        return published_point_ &&
            (callback_phase_ == CallbackPhase::Bar || callback_phase_ == CallbackPhase::Tick);
    }
    // Where a trade at once happens. A script can calculate on the way of a bar while the driver's
    // frame stands at its end already. The notice of a fill has a frame of its own.
    const NativeCurrentPointView& trades_here() const noexcept {
        return calculating() ? *published_point_ : current_frame_->point;
    }
    const order_machine::State* order_state() const noexcept {
        return orders_ ? &orders_->state() : nullptr;
    }
    // The best price since the position was opened. No number while nothing is held.
    double best_price() const noexcept {
        return orders_ ? orders_->balances().best_price : std::numeric_limits<double>::quiet_NaN();
    }
    std::optional<NativeTrailState> trail_state(const native_order::RequestHandle& target) const;
    NativeCurrentExecutionPreview inspect_current_execution(
        const NativeStrategyHost& engine, const NativeCurrentExecution& command,
        detail::ScratchArray<double>* profits = nullptr) const;
    NativeCurrentExecutionResult execute_current(
        NativeStrategyHost& engine, const NativeCurrentExecution& command);
    static const NativeOrderLink* settlement_book(const NativeStrategyHost& engine) {
        if (!engine.execution_consumer_slot_.ptr) return nullptr;
        const auto& consumer = bound(engine);
        return consumer.running() ? consumer.orders_.get() : nullptr;
    }
    // What this execution would do to the present book. The lots are picked as for an
    // order that trades now, but nothing trades. `only` names the openings that a close
    // may take; without it that is every lot. The stage borrows the fill.
    static NativeStrategyHost::NativeSettlementStage what_if(const NativeStrategyHost& engine,
        native_order::ExecutionPlan plan, const execution::SelectedOpeningSet* only,
        const execution::Fill& fill, double fx);
    // A host that owns its book reports the decisions it already made.
    // These journal writes never enqueue a second working order.
    struct OrderSource {
        std::size_t label;
        std::int64_t steps;
    };
    void stage_order_acceptance(std::shared_ptr<native_order::RequestDefinition>, OrderSource);
    native_order::DefinitionRef take_order_acceptance(NativeStrategyHost&, std::uint64_t place,
                                                      OrderSource* source = nullptr);
    native_order::Birth publish_accepted_order(NativeStrategyHost&,
                                               const std::shared_ptr<native_order::RequestDefinition>&);
    void publish_activation(NativeStrategyHost&, native_order::ActivatedEvent event);
    void publish_refused_match(NativeStrategyHost&, const native_order::ExecutionAppliedEvent& match);
    using ChildOrder = std::function<std::shared_ptr<native_order::RequestDefinition>(std::size_t)>;
    using ChildBirth = std::function<native_order::Birth(std::size_t)>;
    // The program hears of it here, or else with the rest of its batch (tell_turns).
    void publish_settled_execution(NativeStrategyHost& engine,
                                   native_order::ExecutionAppliedEvent event, double execution_fx,
                                   std::size_t child_count = 0,
                                   const ChildOrder& child_at = {},
                                   const std::optional<native_order::MarginCallEvent>& call = {},
                                   const ChildBirth& birth_at = {}, bool told_here = true);
    void publish_cancelled_order(NativeStrategyHost&, native_order::DefinitionRef definition,
                                 native_order::CancelReason reason);
    // The legs that a host has on the lot of this fill, a request's own. The row is the fill's
    // place in the journal, and each leg is written as accepted and armed there.
    void publish_opening_legs(std::size_t row, std::size_t count, const ChildOrder& leg_at);
    // The orders of such a host end without the journal. Ends the requests that wait for one that
    // has ended, or for this one, which has just been called anew.
    void end_waiting(NativeStrategyHost&, std::uint64_t called = 0);
    // The link of this run, none before the first one. A front end that brings a queue of its own
    // says so there, as the run begins (NativeOrderLink::trade_in).
    NativeOrderLink* order_link() noexcept { return orders_.get(); }
    // Such a front end leads a walk of its own over the same prices. This is a place on it.
    struct WalkPlace {
        NativeCoordinate at;
        double price;    // the print there, or where the way leads
        double from;     // where that way begins
        bool continuous; // it is the end of a way, no price by itself
    };
    // The program hears of all that has traded in the turns since the last time. The time for that
    // is behind the last turn of a batch.
    void tell_turns(NativeStrategyHost&, int interval_index);
    // The request of this order has its turn at that place. It is decided on as at any price of
    // the driver, and tell_turns() tells the program of its fill. Without an order only
    // that is written down which has started or ended since the last turn.
    void take_turn(NativeStrategyHost&, const WalkPlace&, const order_machine::Order*,
                   double raw, double price, const order_machine::Machine::Take*);
    // The program hears of what was settled in the middle of a call, and that call goes on behind
    // it. A notice that is just being told goes on to it by itself.
    void tell_settled(NativeStrategyHost&, int interval_index);
    // Does an order wait that has this number or a later one?
    bool was_sent(std::uint64_t since) const;
    // Retirement can still refer to the last opened cycle after its final
    // lot closes. The allocator already carries that history across flat.
    static std::int64_t last_opened_cycle(const NativeStrategyHost& engine) noexcept {
        return engine.next_position_cycle_seq_ - 1;
    }
    NativePhysicalPosition position(const NativeStrategyHost& engine) const;
private:
    static NativeExecutionConsumer& slot(const NativeStrategyHost& engine) {
        IExecutionConsumer* consumer = engine.execution_consumer_slot_.ptr.get();
        if (consumer == nullptr) {
            consumer = &const_cast<IExecutionConsumer&>(engine.execution_consumer());
        }
        return static_cast<NativeExecutionConsumer&>(*consumer);
    }
public:
    std::vector<NativeOpenLot> open_lots(const NativeStrategyHost& engine, double mark) const;
    double marked(const NativeStrategyHost& engine, double price) const;
    std::optional<double> host_liquidation_price(const NativeStrategyHost& engine) const;
    // NativeStrategyHost::native_sized_units: the L3 basis arithmetic under the
    // applied spec, as a pure query (R5 N11).
    std::optional<double> sized_units_preview(const native_order::Sized& sized, double price,
                                              double equity, double fx) const;
    NativeRiskState risk_state() const;
    // The consumer `engine` is bound to, read straight off its slot: what
    // NativeStrategyHost::execution_consumer() answers, without that out-of-line
    // (and, on hardened toolchains, stack-protected) call behind every
    // NativeStrategyHost read -- the Pine adapter makes some forty a bar (R5
    // lane PERF-L1). A slot left empty still goes through
    // execution_consumer(), which binds a consumer exactly as it always has.
    static NativeExecutionConsumer& bound(const NativeStrategyHost& engine) {
        auto& native = slot(engine);
        native.note_question();
        return native;
    }
    // The door for the calls that send, move or take back an order. They read less than a
    // question does: the decision they belong to, the next free number, and the last price as
    // the orders have seen it. A bar in whose call nothing else is asked goes by with others.
    static NativeExecutionConsumer& ordered(const BacktestEngine& engine) {
        auto& native = slot(engine);
        if (native.watch_ == Watch::Owed) {
            native.watch_ = Watch::None;
            native.settle_for_question(true);
        }
        return native;
    }
    // The same door for a reader who wants nothing that a quiet bar moves: the
    // settings of the run and its calendar, what the host has said of itself or
    // keeps here, and the point at which the host is called. That is no
    // question, so what quiet bars owe stays owed. settle_for_question holds
    // these answers against those of the ordinary way in a Debug build.
    class Unmoved {
    public:
        explicit Unmoved(const NativeStrategyHost& engine) : run_(slot(engine)) {}
        bool running() const noexcept { return run_.running(); }
        NativeLifecycleKind state_kind() const { return run_.state_kind(); }
        const NativeRunSpec* state_spec() const { return run_.state_spec(); }
        NativeRunPhase state_phase() const { return run_.state_phase(); }
        bool in_run_begin() const noexcept { return run_.in_run_begin(); }
        bool calculating() const noexcept { return run_.calculating(); }
        bool aggregates_input() const noexcept { return run_.aggregates_input(); }
        bool joins_input() const noexcept { return run_.joins_input(); }
        const CacheDefaults::LinkWindows& link_windows() const noexcept { return run_.link_windows(); }
        std::optional<native_calendar::NativeInterval> script_period_interval(std::int64_t stamp) const {
            return run_.script_period_interval(stamp);
        }
        // On the feed's own labels only the calendar answers. Elsewhere the run's clock does,
        // which quiet bars go by. An answer can set it to another day, so there this is a
        // question like any other.
        std::optional<native_calendar::NativeInterval> script_calendar_interval(std::int64_t stamp) const {
            if (!run_.uses_raw_label_partition()) run_.note_question();
            return run_.script_calendar_interval(stamp);
        }
        native_calendar::ClippedDayEdges script_clipped_day_edges(std::int64_t stamp) const {
            return run_.script_clipped_day_edges(stamp);
        }
        // The chart bars without input are the same from the begin of a run on.
        std::optional<std::int64_t> chart_only_after(std::int64_t time) const {
            return run_.chart_only_after(time);
        }
        std::optional<std::int64_t> chart_only_before(std::int64_t time) const {
            return run_.chart_only_before(time);
        }
        bool hears_input() const noexcept { return run_.hears_input(); }
        bool hears_opening() const noexcept { return run_.hears_opening(); }
        bool quiet_point_match() const noexcept { return run_.quiet_point_match(); }
        bool streams_closed_rows(const NativeStrategyHost& engine) const noexcept {
            return run_.streams_closed_rows(engine);
        }
        // Once at each script bar. When every row that may go has been found, not again before
        // another trade has closed. No quiet bar moves either of the two.
        bool begin_closed_row_seal(std::int64_t script_bar_open, std::size_t closed) const noexcept {
            if (run_.closed_trade_seal_bar_ == script_bar_open) return false;
            run_.closed_trade_seal_bar_ = script_bar_open;
            return closed != run_.closed_rows_searched_;
        }
        // A quiet bar writes nothing into the journal.
        bool history_exceeds(std::size_t rows) const noexcept {
            return run_.requests_.history_exceeds(rows);
        }
        // The entries that the account can't pay for and those smaller than one step are counted
        // beside the run. A quiet bar has them, too, and no quiet bar moves the counts.
        void count_asked() const noexcept { run_.count_asked(); }
        void count_unpaid(std::int64_t bar_open_ms, const order_machine::Unpaid& unpaid) const noexcept {
            run_.count_unpaid(bar_open_ms, unpaid);
        }
        void count_small(std::int64_t bar_open_ms, double quantity, double smallest) const noexcept {
            run_.count_small(bar_open_ms, quantity, smallest);
        }
        bool path_high_first(const Bar& bar) const { return run_.path_high_first(bar); }
        std::int64_t chart_open_for(std::int64_t script_open) const {
            return run_.chart_open_for(script_open);
        }
        // The opening on the calendar of the chart bar that shows `stamp`. Nearly always it is the stamp.
        std::int64_t calendar_open_for(std::int64_t stamp) const { return run_.calendar_open_for(stamp); }
        // Where the run's days are stamped. The rows have shown it when the run began.
        std::optional<internal::RowStamps> read_row_stamps() const noexcept { return run_.read_row_stamps(); }
        bool rows_end_at_stamps() const noexcept { return run_.rows_end_at_stamps(); }
        std::optional<std::int64_t> untold_close(std::int64_t until) const noexcept {
            return run_.untold_close(until);
        }
        const SessionDates* shown_days() const noexcept { return run_.shown_days(); }
        const Bar* rows_for_requests(const SymInfo& symbol, const Bar* rows, std::size_t count) const {
            return run_.rows_for_requests(symbol, rows, count);
        }
        std::int64_t opening_for_requests(const SymInfo& symbol, std::int64_t stamp) const {
            return run_.opening_for_requests(symbol, stamp);
        }
        // The chart bars that end with a date which the hours leave out are listed ahead of the quiet bars.
        std::optional<std::int64_t> left_out_close(std::int64_t stamp) const { return run_.left_out_close(stamp); }
        const NativeCurrentPointView* current_point() const noexcept { return run_.current_point(); }
        double calculation_price(double chart_price) const noexcept {
            return run_.calculation_price(chart_price);
        }
        std::int64_t active_fx_time(std::int64_t presented_ms) const noexcept {
            return run_.active_fx_time(presented_ms);
        }
        // The day of an instant on the run's calendar, as session_day_ordinal tells it.
        std::optional<std::int64_t> session_day(std::int64_t ms) const {
            return native_calendar::session_day_ordinal(run_.calendar_, ms, run_.calendar_memo_);
        }
        internal::RuntimeAmbient* pump_ambient() const noexcept { return run_.pump_ambient(); }
        // What the host has parked with the run. The driver writes nothing into it.
        NativeHostState* host_state() const noexcept { return run_.host_state(); }
        NativeHostState* adopt_host_state(std::unique_ptr<NativeHostState> state) const noexcept {
            return run_.adopt_host_state(std::move(state));
        }
        // For recorded plots: a quiet bar owes them no row.
        internal::RowStores& row_stores() const noexcept { return run_.row_stores(); }
        const CacheDefaults& cache_policy_for_run() const noexcept {
            return run_.cache_policy_for_run();
        }
        const ScratchIoPolicy& scratch_io_policy_for_run() const noexcept {
            return run_.scratch_io_policy_for_run();
        }
        const std::string& report_scratch_directory(const NativeStrategyHost& engine) const noexcept {
            return run_.report_scratch_directory(engine);
        }
        // Nothing trades on a quiet bar, so the position and the money stay as they are. A trade
        // would show in the run's digest.
        NativePhysicalPosition position(const NativeStrategyHost& engine) const { return run_.position(engine); }
        double marked(const NativeStrategyHost& engine, double price) const {
            return run_.marked(engine, price);
        }
        // A quiet bar completes no higher bar. The one that does goes the ordinary way.
        std::optional<Bar> series_bar(std::size_t subscription) const { return run_.series_bar(subscription); }
        // The point of the curve that a quiet bar leaves is written at once.
        bool mark_script_report_point(NativeStrategyHost& engine, std::int64_t script_bar_ts) const;

    private:
        NativeExecutionConsumer& run_;
    };
    // Every question to the engine's run comes past here, through bound() or
    // as_native_consumer(); an order can come through ordered(). What quiet bars
    // still owe is written down before anybody looks (Stretch).
    void note_question() const noexcept {
        if (watch_ == Watch::None) return;
        watch_ = Watch::None;
        const_cast<NativeExecutionConsumer*>(this)->settle_for_question(false);
    }
    // For whoever reads the curve or the extremes: the points that quiet bars under way owe, or
    // the equity at their closes, and nothing else (EquityCurve, take_waiting_points). There are
    // none outside of them.
    void make_points() noexcept;
    // For whoever reads the best and the worst of a lot and asks the run for nothing else.
    static void note_question(const NativeStrategyHost& engine) noexcept {
        if (const auto* run = engine.execution_consumer_slot_.ptr.get())
            static_cast<const NativeExecutionConsumer&>(*run).note_question();
    }
    // The run-failure record (include/pineforge/run_failure.hpp) for writers
    // outside the consumer: the text goes to last_error_ and the code, its
    // canonical arguments and that same text to the record, in one call. The
    // getters answer the stored code while its text is last_error_; a
    // non-empty last_error_ no coded writer wrote reads
    // engine_unclassified_error; no failure reads "". Error paths only.
    static void note_failure_record(NativeStrategyHost& engine, std::string text,
                                    RunFailureValue value);
    // Record and latch an idle void-setter refusal; preserve noted first causes. The
    // next begin consumes the latch and keeps the record; a later admitted begin
    // clears it. The failed value was not applied: retrying the start without
    // reapplying it uses the previous value. The text begins "Error before the first
    // bar: " (or "Error on bar N: "). In a run or an open stream the bare reason is
    // recorded and nothing latched; the status is 1 if the refusal has ended it.
    static void latch_void_setter_refusal(NativeStrategyHost& engine,
                                         const std::exception* error) noexcept;
    static void clear_failure_record(NativeStrategyHost& engine) noexcept;
    static const char* failure_code_of(const NativeStrategyHost& engine) noexcept;
    static const char* failure_args_of(const NativeStrategyHost& engine) noexcept;
    static RunFailureValue failure_value_of(const NativeStrategyHost& engine) noexcept;
    static bool cabi_run_results_release_refused(const NativeStrategyHost& engine) noexcept;
    static void note_cabi_run_results_release_refusal(NativeStrategyHost& engine) noexcept;
    static void clear_cabi_run_results_release_refusal(const NativeStrategyHost& engine) noexcept;
    static const char* run_warnings_of(const NativeStrategyHost& engine) noexcept;
    static int write_run_warnings_of(const NativeStrategyHost& engine,
                                     int (*write)(void*, const char*, std::uint64_t), void* context) noexcept;
    static void mark_run_warnings_unavailable(NativeStrategyHost& engine) noexcept;
    void record_run_warning(int sec_id, std::string code, std::string args_json);
    void finish_run_warnings();
    // Whether retained rows answer the latest run/stream_begin call (ledger below):
    // false after a call that never reached begin_ready's reset_run_state() or was
    // refused over a live attempt; true after begin or with no consumer bound.
    // fill_report publishes partial rows on failure except for report_sink_failed:
    // every later read is empty ReportC, even after finish-time sink failure following run success;
    // status, code, arguments and message stay in the run-failure latch. The C stream seam
    // fill_snapshot_report reads the latest reset attempt's rows through the same gate.
    static bool rows_are_current(const NativeStrategyHost& engine) noexcept;
    static void fill_snapshot_report(const NativeStrategyHost& engine, ReportC* out);
    bool run_results_release_busy() const noexcept { return selected_epoch_busy(); }
    void release_run_results() noexcept;
    std::vector<NativeMarketEvent> events_after(uint64_t after_ordinal) const;
    std::vector<NativeMarketEvent> order_events_after(uint64_t after) const;
    void acknowledge_order_events(uint64_t through) noexcept;
    uint64_t order_event_window_start() const noexcept;
    bool visit_events_after(uint64_t after_ordinal, void* context,
                            bool (*visit)(void*, const NativeMarketEvent&)) const;
    // The command rows of events_after(after_ordinal), read in place (the
    // in-place command journal reads). The history is in ordinal order, so those rows are exactly
    // the events from first_command_after(after_ordinal) on (the history's
    // size when there are none); events_after takes its own slice here too.
    // visit_commands_after visits them as the history stood when the call
    // began, in history order, with one COPY per event -- the copy each
    // materialised row was -- so a visitor that appends to the history (a
    // cancel it issues) neither sees what it appended nor holds an event the
    // append reallocated. It stops at, and answers, the first true a visitor returns. Driver points
    // and account rows are never visited. Search and visit read spill pages: either can throw.
    std::size_t first_command_after(uint64_t after_ordinal) const;
    template <class Visit>
    bool visit_commands_after(uint64_t after_ordinal, Visit&& visit) const {
        requests_.check_history_available();
        const auto& history = requests_.history();
        const std::size_t end = history.size();
        // The history only grows inside a run; the size is re-read anyway so
        // a visit can never index past it.
        for (std::size_t index = first_command_after(after_ordinal);
             index < end && index < history.size(); ++index) {
            std::optional<native_order::CommandEvent> transfer;
            const auto& row = requests_.history_row(requests_.history_base() + index, &transfer);
            if (!transfer) transfer.emplace(row);
            if (visit(std::as_const(*transfer))) return true;
        }
        return false;
    }
    uint64_t event_high_water() const noexcept;
    // V19-B, the reader side of the journal window
    // (NativeStrategyHost::native_acknowledge_events /
    // native_event_window_start). acknowledge_events records that the host
    // has read every event through `through_ordinal`: clamped to the event
    // high water, never lowered, and nothing at all outside a running run.
    // event_window_start is the oldest ordinal a read can still return.
    void acknowledge_events(uint64_t through_ordinal) noexcept;
    uint64_t event_window_start() const noexcept { return requests_.retired_through() + 1; }
    // The events of `kind` this run produced that the window let go unread
    // (NativeStrategyHost::native_events_dropped): a command retired before
    // the host acknowledged anything, and every driver point or account row
    // the run's retention does not keep. Zero for every kind under Full.
    uint64_t events_dropped(NativeEventKind kind) const noexcept {
        switch (kind) {
        case NativeEventKind::Command: return dropped_commands_;
        case NativeEventKind::Driver: return dropped_drivers_;
        case NativeEventKind::Account: return dropped_accounts_;
        }
        return 0;
    }
    // The hooks a host can leave out. Its calculation is not among them, and
    // lot excursions and the state hash have questions of their own. The
    // version of the last one that NativeStrategyHost has is no empty one: it
    // takes the price into the curve's largest rise and fall. So the look is
    // left out only for a host that has declared that it measures them itself.
    enum class HostHook : std::uint8_t {
        RunBegin, Input, Tick, TimeframeBar, BarOpen, Recalculate, SubBar, Applied, PrintEnd,
        Terms, Precommit, MarginCall, AnchoredLevel, Halt
    };
    // Does the host have this hook? No, if the call would run the version of
    // NativeStrategyHost itself, or if the host declared that it has none. The
    // kernel skips only work whose one reader is the missing hook, and the run
    // is the one the host would get with an empty hook, value for value.
    bool listens(const NativeStrategyHost& host, HostHook hook) const noexcept {
        return declares(hook) && (own_hooks_ ? hears(hook) : has_own(host, hook));
    }
    static constexpr unsigned bit_of(HostHook hook) noexcept { return 1U << static_cast<unsigned>(hook); }
    // What a host says of its hooks, all of them until it says otherwise. A
    // capability of the host, kept across runs and folded into nothing.
    void declare_hook(HostHook hook, bool implemented) noexcept {
        const unsigned bit = bit_of(hook);
        declared_hooks_ = static_cast<std::uint16_t>(
            implemented ? declared_hooks_ | bit : declared_hooks_ & ~bit);
        if (running_spec_) fill_asks_ = asks_of_fills();
    }
    bool declares(HostHook hook) const noexcept {
        return (declared_hooks_ >> static_cast<unsigned>(hook) & 1U) != 0;
    }
    void declare_bar_open_hook(bool implemented) noexcept { declare_hook(HostHook::BarOpen, implemented); }
    void declare_tick_hook(bool implemented) noexcept { declare_hook(HostHook::Tick, implemented); }
    void declare_precommit_hook(bool implemented) noexcept { declare_hook(HostHook::Precommit, implemented); }
    bool has_bar_open_hook() const noexcept { return declares(HostHook::BarOpen); }
    bool has_tick_hook() const noexcept { return declares(HostHook::Tick); }
    // Called by the constructor of NativeStrategyHost, while the object is no
    // more than that: its functions are the ones listens() compares with.
    static void note_base_host(const NativeStrategyHost& host) noexcept;
    // Every bar asks for two of the hooks and every fill for four. A host keeps
    // its functions and its bases while it lives, so the begin of a run looks at
    // them once. Until then the two of a bar are called, and an empty one
    // changes nothing.
    void note_hooks(const NativeStrategyHost& host) noexcept;
    bool hears_opening() const noexcept { return hears(HostHook::BarOpen); }
    bool hears_input() const noexcept { return hears(HostHook::Input); }
    // The report settings of the run in flight, or of the last one that began.
    bool report_every_look() const noexcept { return report_every_look_; }
    bool report_entry_fee_when_paid() const noexcept { return report_entry_fee_when_paid_; }
    bool fills_raise_position_peaks() const noexcept { return fills_raise_position_peaks_; }
    // Whose bounds the bars of a series have (NativeRunSpec::series_on_chart_grid).
    // The trading hours end one that they cut, at the close as at a break
    // (TimeframeAggregator::set_hours_end_bars and reopening_from): it comes with
    // the last input of the hours and holds nothing from behind the close. Where a
    // stream has told a day at its close, the inputs behind it are in no day, and
    // the next one does not begin with them. A week or a month is dated by its
    // first day with a bar, unless a list of dates names its first day. On the
    // grid, a bar behind the close belongs to its cell, and a cell that a break
    // cuts comes with the first input after it, unless its grid ends there. The
    // first week or month of a run round the clock is dated by the day on which it
    // opens, and so is every one in hours whose night before a break opens on the
    // trading date before its own (native_calendar::splits_overnight). Round the
    // clock a day, a week or a month that has bars of its own waits for its close
    // there, whatever the type, and so does every bar where the hours leave no close
    // between two days. A bar that waits for its close ends there with the
    // chart's bar that reaches it, whether or not that one's last input came
    // (BacktestEngine::aggregate_request_input).
    bool series_on_chart_grid() const {
        const auto* spec = spec_ptr();
        return spec && spec->series_on_chart_grid;
    }
    // Whether each bar of a series that a day's data leave open waits for the next
    // session (NativeRunSpec::series_wait_for_close), also where the type ends it.
    bool series_wait_for_close() const {
        const auto* spec = spec_ptr();
        return spec && spec->series_wait_for_close;
    }
    // How far ahead of its close a day stops that closed early. Exchanges that close early do so by more than an hour,
    // but for a few days of single markets, which need their hours told. A day that lacks less can be that of a thin
    // market, and there are hours whose close lies a little behind the last trade of each day.
    static constexpr std::int64_t least_early_close_ms = 3'600'000;
    // The broker-state hash's closed-row half (pineforge-broker-state/v22,
    // NativeStrategyHost::broker_state_hash_from_execution_hash): a running digest
    // of `rows`' six folded fields, each final row folded once. See the
    // definition for the finality rule. closed_rows_digest_holds re-folds the
    // rows the digest has taken and answers whether they still match: the
    // Debug check a run's end makes, and a witness's probe.
    uint64_t closed_rows_digest(const TradeLedger& rows) const;
    bool closed_rows_digest_holds(const TradeLedger& rows) const;
#ifndef NDEBUG
    // Per-thread count of actual six-field row folds, including pending
    // answers, verification and sealing. No counter or accessors in Release;
    // these static functions add no consumer state or layout difference.
    static std::uint64_t debug_closed_row_fold_work() noexcept;
    static void reset_debug_closed_row_fold_work() noexcept;
    // The inputs of declared series that took a whole step, per thread.
    static std::uint64_t debug_series_steps() noexcept;
#endif
    // NativeStrategyHost::native_closed_rows_amended: the rows from `first` on
    // changed after they were final; the next read folds them again.
    void closed_rows_amended(std::size_t first) { rewind_closed_rows(first); }
    // L8c: these are storage-boundary seeds of folds already represented by
    // the logical closed-row sequence, not additional decision/hash inputs.
    // The kernel retains the two signed sums and the net at the boundary for
    // amendments of the unsealed tail.
    struct ClosedTradePrefix {
        std::size_t base = 0;
        std::uint64_t rows_digest = 1469598103934665603ULL;
        double source_gains = 0.0;
        double source_losses = 0.0;
        double pnl = 0.0;
    };
    bool streams_closed_rows(const NativeStrategyHost& engine) const noexcept;
    const std::string& report_scratch_directory(const NativeStrategyHost& engine) const noexcept;
    std::size_t closed_rows_final() const noexcept { return closed_rows_final_; }
    std::size_t resident_closed_row_checkpoints() const noexcept {
        return closed_row_prefix_.size();
    }
    const ClosedTradePrefix& closed_trade_prefix() const noexcept { return closed_trade_prefix_; }
    // Up to where the rows may go at the open of this script bar. The rows of the last
    // exit time and the row before them follow later, which is their place among the
    // other records of the file.
    std::size_t closed_rows_sealable(const TradeLedger& rows, std::int64_t script_bar_open) const;
    // Publish immutable rows in wire order without retiring the ledger yet.
    void publish_closed_rows(NativeStrategyHost& engine, std::size_t global_end) const;
    void seal_closed_rows(NativeStrategyHost& engine, std::size_t global_end);
    // Complete report folds from the sealed prefix, resident rows and the
    // presented open-lot view. The engine owns the no-copy report path.
    void finish_streamed_trade_metrics(const NativeStrategyHost& engine, ReportC* out,
                                      const TradeC* open_rows, int count) const;
    pf_report_sink_summary_v1 finish_report_sink_summary(const NativeStrategyHost& engine,
        const TradeC* open_rows, int count, std::size_t trade_window = 0) const;
    // Non-FULL capture rebuilds terminal rows without an owning open-lot view.
    pf_report_sink_summary_v1 finish_report_sink_summary(const NativeStrategyHost& engine) const;
    void reserve_driver_log(std::size_t expected_points);
    int64_t decision_floor() const noexcept {
        return has_floor_ ? decision_floor_ms_ : std::numeric_limits<int64_t>::min();
    }
    uint64_t high_water() const noexcept { return consumed_high_water_; }
    void reject_inherited_on_bar(NativeStrategyHost& engine);
    // Report truth at the host's own cadence
    // (NativeReportPolicy::KernelRecordedAtHostMarks): the host marks the
    // script bar it has just published and the kernel records the point.
    // Reporting only; false outside a running HostMarks run. The run's extremes
    // count the point, unless the host has said that its account takes the looks
    // itself (HostHook::Halt).
    bool mark_script_report_point(NativeStrategyHost& engine, int64_t script_bar_ts) const;
    std::optional<Bar> series_bar(std::size_t subscription) const;
    struct SubscriptionBar {
        Bar bar;
        int input_count;
        NativeStrategyHost::SecurityEvalAmbient ambient;
    };
    // Removing or replacing a feed ends the previous writer's ownership.
    void forget_subscription_feed(const std::string& timeframe) noexcept;
    // NativeStrategyHost::declare_timeframe_subscriptions_result: replace the
    // staged list from inside on_native_run_begin, before the kernel
    // registers. The bool spelling on the host is this answer's status.
    NativeSetupResult declare_timeframe_subscriptions(
        std::vector<NativeTimeframeSubscription> declared);
    // NativeStrategyHost::declare_auxiliary_feed_result: replace the staged
    // feed from inside on_native_run_begin, before the kernel registers.
    NativeSetupResult declare_auxiliary_feed(std::optional<NativeAuxiliaryFeed> declared);
    // NativeStrategyHost::append_auxiliary_bars_result: a realtime stream's
    // later bars of the declared feed, queued for the next accepted input.
    // The bool spelling on the host is this answer's status.
    NativeAuxiliaryAppendResult append_auxiliary_bars(NativeStrategyHost& engine, const Bar* bars,
                                                      std::size_t n);
    // L5 calculation timing readbacks. The partial bar is the lookahead-free
    // bar so far at the current cursor; the two counters are observation of
    // the recalculation cadence, never matching state.
    std::optional<Bar> partial_bar() const;
    bool running_calculations() const noexcept { return stream_marks_ == NativeStreamMarks::Calculation; }
    bool has_stream_marks() const noexcept { return has_stream_marks_; }
    uint64_t recalculation_count() const noexcept { return recalculations_; }
    uint64_t recalculations_skipped() const noexcept { return recalculations_skipped_; }

    // The generic mark-to-market report producer: one row per open physical
    // lot at `mark_price`, dated `mark_time_ms` on `interval_index`, appended
    // to the engine's range-end row space through the same non-mutating row
    // builder every full close uses. Returns the summed NET row P&L.
    //
    // Reporting only: the live book, the realized sums, the equity curve and
    // every hash are left exactly as the run left them, so calling this can
    // never move a fill or a continuation. The caller owns the policy around
    // it — when to mark, what to clear first, and whether anything downstream
    // of the rows (an equity point, an extreme, a row order) is re-derived
    // from them. That is what lets the kernel's own run-end producer below
    // and a host with a different report shape share one loop instead of
    // each carrying its own (R5 audit lane Q6, first-round duplicate D5).
    //
    // The rows convert at `account_fx`, the rate the caller names for the
    // mark (a host whose mark is its own report point passes that point's
    // rate); nothing here reads the engine's presented clock. `counted` says
    // whether the report's totals take them in like closes.
    double append_open_position_report_rows(
        NativeStrategyHost& engine, double mark_price, int64_t mark_time_ms,
        int interval_index, double account_fx, bool counted = true) const;

    // The per-point guards in front of drain_queued_notifications,
    // recalculate_at_modeled_point and the three margin check points skip
    // each body exactly where it would return on its first test (the
    // reused per-pump storage). Off, every guard calls its body, which makes that test itself:
    // the pre-lane computation, kept so tests/test_native_lean_path.cpp can
    // hold the two equal bit for bit. No host reaches it.
    void set_point_guards(bool enabled) noexcept { point_guards_ = enabled; }

    // Count the visits that skip order collection. Turning this off lets
    // the same prices run through the whole matcher for comparison, those
    // on the way of a bar too (Run::ask_first).
    void set_quiet_point_match(bool enabled) noexcept { quiet_point_match_ = enabled; }
    bool quiet_point_match() const noexcept { return quiet_point_match_; }
    uint64_t quiet_points() const noexcept { return quiet_points_; }

    // The library's per-thread runtime state (runtime_ambient.hpp) for the
    // length of one pump (the per-pump state cache). The first call inside a pump makes
    // this consumer's block the calling thread's block in force, holding the
    // values that were in force, and the outermost pump's end hands it back
    // (PumpScope); outside a pump the answer is null. A host that sets the TA
    // bar context, the EMA seeding default or the chart day partition around
    // each calculation (internal::Ambient*Scope) then writes this block as
    // plain memory instead of reaching thread-local storage at every write;
    // every reader still finds the block through the thread, so it reads the
    // values it read before. Library state, not run state: folded into nothing.
    internal::RuntimeAmbient* pump_ambient() noexcept {
        if (!projection_deferred_ || !runtime_ambient_enabled_) return nullptr;
        if (!ambient_thread_) {
            ambient_covered_ = internal::install_runtime_ambient(ambient_);
            ambient_thread_ = &internal::tl_runtime_ambient;
            ++ambient_installs_;
        }
        return &ambient_;
    }
    // Off, pump_ambient answers null and every scope reaches the thread's
    // state through the accessors, as before the block existed; the count is
    // the pumps that installed the block this run (reset at every begin). Both
    // exist so tests/test_native_runtime_ambient.cpp and
    // tests/test_adapter_runtime_ambient.cpp can hold the two paths equal and
    // see the block taken; no host reaches either.
    void set_runtime_ambient(bool enabled) noexcept { runtime_ambient_enabled_ = enabled; }
    uint64_t runtime_ambient_installs() const noexcept { return ambient_installs_; }
    // consume_matched_request's one-lot stage, carried from a fill's preview
    // to its settlement (the per-pump state cache: NativeSettlementStage::preview
    // and OneLot::settle_kept). Off, every settlement reads its stage again;
    // the count is the settlements this run took from a
    // carried stage (reset at every begin). Both exist so
    // tests/test_native_settlement_carry.cpp can hold the two paths equal and
    // see the carry taken; no host reaches either.
    void set_settlement_carry(bool enabled) noexcept { settlement_carry_ = enabled; }
    uint64_t carried_settlements() const noexcept { return carried_settlements_; }
    // This run's calls of on_native_bar_open, none for a host without the hook.
    uint64_t opening_calls() const noexcept;
    // How many report digests this run has worked out, how often it wrote one
    // of their parts that stand until their owner changes, and how many words
    // it wrote down for all its report points. How many names of orders at the
    // last point are still numbers, as nobody has asked for their digits, and
    // how many requests are held in place of their words.
    uint64_t mixed_digests() const noexcept;
    uint64_t written_digest_parts() const noexcept;
    uint64_t written_digest_words() const noexcept;
    uint64_t waiting_digest_names() const noexcept;
    uint64_t held_digest_requests() const noexcept;
    // The most that a run keeps for the digest of its last report point.
    static std::uint64_t report_digest_bytes() noexcept;
    // One list of marks for the lots that are open where the input ends (engine_report.cpp). Its rows
    // lie in a file, and one window of them in memory.
    static std::uint64_t lot_marks_bytes() noexcept;
    // The heads of the driver's own windows, which every run has from its begin on.
    static std::uint64_t window_heads_bytes() noexcept;
    // The names of a trace that a run finds in memory: so many of them, by the bytes for names, and
    // none that is longer. One takes under 192 bytes there.
    static constexpr std::size_t traced_name_chars = 64;
    static constexpr std::size_t traced_names(std::size_t budget) noexcept { return budget / 192; }
    // Mix a digest now, keep it for a later reader, or mix the one that was kept.
    enum class Fold { Now, Later, Kept };
    struct ReportDriver; // the driver's own values as they were at a report point

    // The work of this run's fills in steps, counted anew at every begin. A
    // test's probe, never read by the run.
    struct FillWork {
        uint64_t copies = 0; // fills taken out of the journal by value
        uint64_t frames = 0; // frames made for the program's hooks and calculations behind a fill
        uint64_t moved = 0;  // times the bar's context was moved to the place of a fill
        // Turns whose price or size was not the order's own: the program was
        // asked for its terms, or the book decided its size or its shape.
        uint64_t terms = 0;
        // How often the journal was asked for the time of an order's call. Its number says all
        // else of its age, so none where no call has a later time than the price.
        uint64_t looks = 0;
        // How often what a fill takes from its order was worked out: once for each fill.
        uint64_t checks = 0;
        uint64_t steps = 0;  // turns that bound a close to its lots first
        uint64_t moves = 0;  // fills written elsewhere first, then moved into the journal
        // How often an order was looked up for its turn: when the turn comes, and once
        // more only if a start or a trail comes before it.
        uint64_t finds = 0;
        uint64_t contexts = 0; // points written down for the questions to the journal, one for each visit
        uint64_t pictures = 0; // whole points drawn for the notices of the queue's fills
    };
    FillWork fill_work() const noexcept;

    // The request book and the replacement identity used for cohort membership.
    const native_order::WorkingRequestCore& request_core() const noexcept { return requests_; }
    const native_order::WorkingRequestCore* settlement_journal() const {
        const auto* spec = state_spec();
        return spec && spec->identity == requests_.identity() && requests_.instance_->windows
            ? &requests_ : nullptr;
    }
    const CacheDefaults::NativeWindows& host_windows() const {
        return requests_.instance_->configured;
    }
    detail::NativeWindowStats& host_peaks() { return requests_.instance_->peaks; }
    // Input owners may be installed outside a pump or by another host's
    // callback. Always register their bytes against this consumer's sink.
    detail::RunCacheDiagnosticsScope input_cache_scope() noexcept {
        return detail::RunCacheDiagnosticsScope(run_cache_diagnostics_);
    }
    const native_calendar::SessionCalendar& callback_calendar() const noexcept { return calendar_; }

    // The host's parked lookup cache (NativeHostCache), or null. A host adopts
    // one per run and it lives until the next run begin or the next adoption.
    // Off, the consumer holds none and refuses adoption, so a host asks anew
    // for what it would have kept: the switch exists so
    // tests/test_adapter_in_place_reads.cpp can hold what the Pine adapter
    // keeps equal to what it asks; no host reaches it.
    NativeHostCache* host_cache() const noexcept { return host_cache_.get(); }
    NativeHostCache* adopt_host_cache(std::unique_ptr<NativeHostCache> cache) noexcept {
        if (!host_cache_enabled_) return nullptr;
        host_cache_ = std::move(cache);
        return host_cache_.get();
    }
    void set_host_cache(bool enabled) noexcept {
        host_cache_enabled_ = enabled;
        if (!enabled) host_cache_.reset();
    }
    // The host's opaque state (NativeHostState), or null. A host adopts one per
    // run; it lives until the next adoption, the consumer's destruction, or the
    // reset in begin_ready. That reset runs only after the final pre-host
    // abort/projection check has passed, and before on_native_run_begin, so a
    // host adopts from the run-begin hook or later. A state adopted earlier,
    // including in prepare_native_begin, is dropped by that reset if the begin
    // reaches it. Independent of set_host_cache: no switch, no fallback, and
    // neither call allocates (the host allocates first, so a failure surfaces
    // there). The consumer never reads, hashes or records it.
    NativeHostState* host_state() const noexcept;
    NativeHostState* adopt_host_state(std::unique_ptr<NativeHostState> state) noexcept;
    // V19-B: under NativeEventRetention::Window the journal retires what its
    // host acknowledged at every script-bar boundary. This switch retires at
    // every driver point instead -- the most any reader can lose -- so a run
    // whose trades match its Full twin's proves that no kernel read touches a
    // retired event (tests/test_native_event_retention.cpp, and the corpus
    // and battery under -DPINEFORGE_STRESS_RETIRE_EVERY_POINT). A choice of
    // how early the window closes, never run state; no host reaches it.
    void set_retire_every_point(bool enabled) noexcept { retire_every_point_ = enabled; }
    // V19-B: keep `retention` of the event record instead of what the spec
    // declares, from the next begin on (nullopt restores the spec's). For a
    // test that reads a whole run's events from a host whose spec it does not
    // write -- the Pine host declares Window -- a readback choice alone: the
    // spec, its digest and every decision are the spec's. The live runner calls it too.
    void set_retention_override(std::optional<NativeEventRetention> retention) noexcept {
        retention_override_ = retention;
        if (running_spec_) fill_asks_ = asks_of_fills();
    }
    // The ExecutionAppliedEvents this run committed, retained or retired: what
    // a host that counts its fills reads once the window has retired them.
    // Derived, folded into nothing.
    std::uint64_t applied_event_count() const noexcept { return requests_.event_digest().fills; }

private:
    struct CurrentExecutionFrame {
        NativeCurrentPointView point;
        uint64_t acceptance_cutoff = 0;
        bool held = false;
    };
    // The frame of the callback that runs, if one does. Its context lives on
    // without it as callback_context_, so a callback that takes up its frame
    // copies no context. Whoever settles a fill inside a calculation lends the
    // notice another frame, and what the calculation reads stands still.
    class FrameSlot {
    public:
        FrameSlot() = default;
        FrameSlot(const FrameSlot& other) : own_(*other.frame_) {}
        FrameSlot& operator=(const FrameSlot& other) {
            *frame_ = *other.frame_;
            return *this;
        }
        bool has_value() const noexcept { return frame_->held; }
        explicit operator bool() const noexcept { return frame_->held; }
        CurrentExecutionFrame* operator->() noexcept { return frame_; }
        const CurrentExecutionFrame* operator->() const noexcept { return frame_; }
        const CurrentExecutionFrame& value() const {
            if (!frame_->held) throw std::bad_optional_access();
            return *frame_;
        }
        NativeDecisionContext& context() noexcept { return frame_->point.decision; }
        const NativeDecisionContext& context() const noexcept { return frame_->point.decision; }
        // Takes up a frame at the context as it stands.
        void emplace(double price = 0.0,
                     NativeCurrentQuoteKind quote_kind = NativeCurrentQuoteKind::MarketDecision,
                     uint64_t quote_origin_ordinal = 0, uint64_t cutoff = 0) noexcept {
            frame_->point.price = price;
            frame_->point.quote_kind = quote_kind;
            frame_->point.quote_origin_ordinal = quote_origin_ordinal;
            frame_->acceptance_cutoff = cutoff;
            frame_->held = true;
        }
        void reset() noexcept { frame_->held = false; }
        // The callbacks go on in another frame, which begins as this one stands.
        void lend(CurrentExecutionFrame& other) noexcept {
            other = *frame_;
            frame_ = &other;
        }
        // They are back in their own: as it stood, or as they left the other.
        void take_back(bool as_left) noexcept {
            if (as_left) own_ = *frame_;
            frame_ = &own_;
        }

    private:
        CurrentExecutionFrame own_;
        CurrentExecutionFrame* frame_ = &own_;
    };
    // Stable append-only history index, never a borrowed element reference.
    struct AppliedNotification {
        // Where an order of the queue has filled, and at which price. What else there is to
        // see around the fill is the bar's own, and the frame has it.
        struct Place {
            Place(const NativeCoordinate& at, std::int64_t floor, double paid) noexcept
                : coordinate(at), floor_ms(floor), price(paid) {}
            NativeCoordinate coordinate;
            std::int64_t floor_ms;
            double price;
        };
        using Point = std::variant<NativeCurrentPointView, Place>;
        std::size_t history_index = 0;
        uint64_t ordinal = 0;
        // The point that is shown around the fill. A program's own execution keeps the one
        // that it was presented. For an order of the queue it is drawn when a hook, a limit
        // or a digest asks for it (shown_point).
        Point point;
        // History index of the MarginCallEvent this fill recorded, when the
        // filled request was the kernel's own liquidation. Absent for every
        // host request, which is the whole population of a run without a
        // margin model.
        std::optional<std::size_t> margin_call_index;
        // The rows that the fill has closed. The journal's row has them too, so the
        // run's hash takes them from there.
        std::size_t first_trade = 0, end_trade = 0;

        AppliedNotification() = default;
        AppliedNotification(std::size_t row, uint64_t number, const NativeCoordinate& where,
                            std::int64_t floor_ms, double paid)
            : history_index(row), ordinal(number), point(std::in_place_type<Place>, where, floor_ms, paid) {}

        const NativeCoordinate& coordinate() const noexcept {
            const auto* place = std::get_if<Place>(&point);
            return place ? place->coordinate
                         : std::get_if<NativeCurrentPointView>(&point)->decision.coordinate;
        }
        double price() const noexcept {
            const auto* place = std::get_if<Place>(&point);
            return place ? place->price : std::get_if<NativeCurrentPointView>(&point)->price;
        }
        void note(std::size_t first, std::size_t closed) noexcept {
            first_trade = first;
            end_trade = first + closed;
        }
    };
    struct ResolvedCandidate {
        native_order::ExecutionPlan physical = execution::Flatten{};
    };
    // What it would trade. The plan is handed on by address, so it lies in memory. These
    // numbers are handed on by value and need no room there.
    struct FillNumbers {
        execution::Status status = execution::Status::Applied;
        double closed_units = 0.0;
        double opened_units = 0.0; // below 0 for a sale
        double current_ticket = 0.0;
    };
    std::optional<NativeCurrentRefusal> validate_current_execution(
        const NativeStrategyHost& engine, const NativeCurrentExecution& command) const;
public:
    std::optional<NativeCurrentRefusal> activate_current_stop_limit(
        NativeStrategyHost& engine, const native_order::RequestHandle& target);
private:
    NativeCoordinate current_execution_coordinate(uint64_t ordinal) const;
    // Where a trade at once starts from: the price that it meets, or the tick nearest to it.
    static double start_at_once(const NativeStrategyHost& engine, double price, NativeCurrentPriceRule rule);
    // The answer of inspect_current_execution. It can leave the book in another unit.
    NativeCurrentExecutionPreview preview_current_execution(
        const NativeStrategyHost& engine, const NativeCurrentExecution& command,
        detail::ScratchArray<double>* profits) const;
    using FillStage = NativeStrategyHost::NativeSettlementStage;
    using StageRoom = detail::Room<FillStage, /*apart=*/true>;
    template <Fold form = Fold::Now>
    std::uint64_t continuation_prefix(std::size_t deferred) const noexcept;
    std::uint32_t declared_pieces() const noexcept;
    std::uint32_t seldom_pieces(std::uint32_t declared) const noexcept;
    template <class F, class Sums> void fold_carried(F& f, const Sums& sums) const noexcept;
    // The digest of the last report point, whole, worked out from what was kept of it.
    std::uint64_t last_point() const noexcept;
    void finish_script_hash() const noexcept;
    struct ExecutionBooks;
    // `unit` is the unit that the counts of the delivery stand in, `step` the declared
    // step or 0. `orders` knows which opening each lot is from, where they have opened the
    // lots. Only the lots that the fill cuts are read.
    static void stage_cuts(FillStage&, const NativeStrategyHost&, const NativeOrderLink::Delivery&,
                           const native_order::ExecutionPlan&, double fx,
                           const order_action::SizeStep& unit, const order_action::SizeStep& step,
                           const NativeOrderLink* orders = nullptr);
    void price_fill(FillStage&, const NativeOrderLink::Fill&, double price,
                    const detail::LotBook& lots) const;
    // Each order comes here before it is counted: with the units that it can open, or with none.
    // The book then counts in the finest unit with room (Machine::make_room), and so do `books`.
    // `replaced` is the number of the order that goes for this one, 0 if none does.
    void make_room(double units, ExecutionBooks* books = nullptr, std::uint64_t replaced = 0) const {
        if (!orders_->has_room(units)) look_for_room(units, books, replaced);
    }
    void look_for_room(double units, ExecutionBooks* books, std::uint64_t replaced) const;
    // The units that this money buys, whole in the unit of the book. `asked`: before any cut.
    std::optional<double> bought_units(const native_order::Sized&, double price, double& asked,
                                       ExecutionBooks* books = nullptr, std::uint64_t replaced = 0) const;
    // What a size has beyond its count in the unit of the book stays with its lot and, in a
    // run that declares no step, with its request.
    double asked_size(double units) const;
    bool beyond_counts(const NativeStrategyHost& engine,
                       const native_order::LiveRequest& live) const;
    // Finds the numbers of a candidate that acts by `plan`, at the account-currency rate `fx`
    // the execution converts at. It spends the lots that `books` says it takes. An order that
    // is not `sized` yet gets its size in `row`. `asked` is a size worked out for this
    // candidate, before its cut to whole units, or with a declared step the size that a close
    // was sent with. `count` is the answer of left_by_group. With `cuts` the lots that the
    // order would take are read into a stage. Without them the counts answer, and the
    // settlement is left to go by what has traded. It says whether the stage is made: a lot
    // that is not the machine's own has to be found before the trade.
    bool inspect_candidate(const NativeStrategyHost& engine,
        const native_order::LiveRequest& live, ExecutionBooks& books, StageRoom& stage,
        NativeOrderLink::Delivery& row, double resolved, double fx,
        const native_order::ExecutionPlan& plan, bool sized, double asked,
        const std::optional<order_machine::Steps>& count, bool cuts, FillNumbers& inspect) const;
    // Do the counts say to the last bit what this order closes and opens? `turn`: its row,
    // if it comes with a size.
    bool counts_decide(const native_order::LiveRequest&, const NativeOrderLink::Delivery* turn) const;
    // Are the lots that a close of this size takes the same ones in the program's list?
    bool takes_own_lots(const NativeStrategyHost&, const order_machine::Scope& takes,
                        order_machine::Steps closing) const;
    // Gives a close of everything its size, in `row` and in units in `books`, if each lot
    // that it takes is its count and the same one in the program's list.
    void size_held(const NativeStrategyHost&, ExecutionBooks& books,
                   NativeOrderLink::Delivery& row) const;
    // What is held before a fill, by the account's count. Only where a lot can be uneven are
    // the lots read.
    inline void count_book(const NativeStrategyHost&, ExecutionBooks&) const;
    // The level an order works at when its turn comes, none for one at market.
    std::optional<double> working_level(const native_order::LiveRequest&, bool buy) const;
    NativeExecutionTermsFacts build_terms_facts(
        const NativeStrategyHost& engine, const native_order::LiveRequest& live,
        const native_order::EvaluationContext& evaluation, ExecutionBooks& books,
        native_order::NativeCandidatePriceKind price_kind,
        NativeCurrentPriceRule price_rule, double raw_price,
        double default_resolved_price, bool shared_cursor_collision = false) const;
    // What an order does with the units of its turn. `counted` are those of a size that was
    // open until now, or the count of the turn. Without it they are what the journal has left.
    native_order::ExecutionPlan plan_of(const native_order::LiveRequest& live, bool is_buy,
                                        native_order::OpeningShape shape,
                                        const std::optional<double>& counted,
                                        const ExecutionBooks& books) const;
    // L3 kernel sizing bases. resolve_sized_units answers the units a Sized
    // opening or a ScopeFraction reduce claims at this candidate; nullopt is
    // the nonrepresentable basis the matching path reports as TermsUnresolved.
    // `asked` receives what the money buys, or the share of a scope fixed at the
    // call, before its cut to whole units.
    // `lowered` is what its group has taken of the size so far.
    std::optional<double> resolve_sized_units(
        const NativeStrategyHost& engine, const native_order::LiveRequest& live,
        const NativeExecutionTermsFacts& facts, double* asked = nullptr, double lowered = 0.0,
        ExecutionBooks* books = nullptr) const;
    // What a fill goes by whose program answers for the terms, or whose size or shape the
    // book decides. work_out_terms writes it. Any other order fills in the units that it
    // names, and has none of this.
    struct FillTerms {
        native_order::ExecutionTerms terms;
        // The same terms, where they are not the ones the order came with. The row of a turn
        // that ends without a fill says them.
        std::optional<native_order::ExecutionTerms> attempt;
        // What is left to fill of a size that was open until now.
        std::optional<double> open;
        std::optional<double> trigger_level; // the level it works at, none at market
        native_order::ExecutionScope scope;  // what its receipt says of the lots it can take
        double fx = 1.0;          // the account's rate at this moment
        double lowered = 0.0;     // what its group has taken of a size that was open
        double asked = 0.0;       // the size before its cut to whole units
        bool is_buy = false;
        bool reshaped = false;    // it turns the position, or only closes the other side
        bool restated = false;    // the program's answer has a size or a shape that the call didn't have
    };
    // The checks of such terms, for a turn and for a look ahead alike. `out` comes in with
    // the program's answer and with what its group has taken of a size that is open. `size`
    // is what the book gives an order that the program has not sized. A reason: the order
    // cannot trade on these terms.
    std::optional<native_order::MatchRejectReason> agree_on_terms(
        const NativeStrategyHost& engine, const native_order::LiveRequest& live, ExecutionBooks& books,
        std::optional<double> size, FillTerms& out) const;
    // A double can't show every cut of a large size, but its count can. This is what its group
    // leaves of an opening on these terms, or without any of one that fills as it was sent,
    // where its units read as another count. `turn` is its row, which counts in this `unit`.
    std::optional<order_machine::Steps> left_by_group(
        const native_order::LiveRequest& live, const FillTerms* agreed,
        const NativeOrderLink::Delivery* turn, const order_action::SizeStep& unit) const;
    // Why a turn ends without a fill, and the terms its row names. When the run
    // itself has stopped, no row is written.
    struct TurnEnd {
        bool stopped = false;
        std::optional<native_order::MatchRejectReason> rejection;
        std::optional<native_order::ExecutionTerms> attempted;
    };
    // The program's answer for the terms. They come in as the order has them, and stay so
    // for a program that doesn't answer. False: the run has failed.
    bool ask_for_terms(NativeStrategyHost& engine, const NativeExecutionTermsFacts& facts,
                       native_order::ExecutionTerms& terms);
    // `out` comes in with the price the order was offered at. `named`: what the program has
    // answered ahead of the order, and it isn't asked again. No answer: the turn goes on.
    std::optional<TurnEnd> work_out_terms(
        NativeStrategyHost& engine, const native_order::LiveRequest& live,
        const native_order::EvaluationContext& evaluation, double raw_price,
        native_order::NativeCandidatePriceKind price_kind, NativeCurrentPriceRule price_rule,
        bool shared_cursor_collision, const NativeOrderLink::Delivery* delivery,
        ExecutionBooks& books, FillTerms& out, const native_order::ExecutionTerms* named);
    // Writes such terms to the order before it fills. False: the run has failed.
    bool bind_terms(NativeStrategyHost& engine, const native_order::RequestHandle& handle,
                    const native_order::EvaluationContext& evaluation,
                    native_order::TermsResolvedInput input, const FillTerms& agreed);
    // Whether `units` is a FIFO boundary of the scope -- the balance
    // of the scope's lots, in book order, through one of them: the head
    // lot's own size, a prefix, the whole scope. The quantity grid admits
    // such a Reduce as it stands (the representable-quantity refusal change).
    // With `or_more` a size beyond the whole scope is one, too. The program's own sum
    // of these lots always is one.
    bool scope_boundary_units(const NativeStrategyHost& engine,
                              const order_machine::Scope& takes, double units, bool or_more) const;
    // Does a program get this size when it adds up the sizes of these lots, one after the other?
    // Each addition rounds, so a long sum of large sizes can stand beside what they hold. With
    // `all` every lot has to be in it, otherwise the oldest ones will do. This goes over the
    // lots, so ask it only where the order would be refused.
    bool added_up(const NativeStrategyHost& engine, const order_machine::Scope& takes,
                  double units, bool all) const;
    std::optional<double> unclaimed_units(const NativeStrategyHost& engine,
                                          const native_order::LiveRequest& live,
                                          double basis) const;
    // The exposure a ScopeBasis::AtAcceptance fraction freezes.
    std::optional<double> placement_scope_units(
        const NativeStrategyHost& engine, const order_machine::Scope& takes) const;
    struct FillPreview;
    // The one-lot pass of a fill that has traded what the inspection has seen, if it leaves
    // no older lot behind it. The units stand in its numbers, and the account that has
    // booked the fill still has its fee.
    bool settles_alone(const NativeStrategyHost&, const NativeOrderLink::Delivery&,
                       double price, double fx, const FillNumbers&, FillPreview& out) const;
    // Settles any other fill of this order: one that leaves older lots behind it, or whose lots
    // have been shown.
    static execution::Result settle_stage(NativeStrategyHost&, FillStage&,
                                          const NativeOrderLink::Queue::Words&,
                                          const execution::PhysicalExecutionContext&);
    std::optional<NativePrecommitVerdict> consult_host(
        NativeStrategyHost& engine, const FillStage& stage, const execution::Fill& fill,
        const execution::PhysicalExecutionContext& context, bool asked,
        native_order::ExecutionScope& scope, FillPreview& shown);
    // These answer where the journal keeps the row that ended the turn, or `no_row`: the
    // order was gone, or the run has failed. A plain number comes back in a register.
    static constexpr std::size_t no_row = std::numeric_limits<std::size_t>::max();
    // It has the order as it was looked up. `traded` is the order's one row: what its turn
    // came with, then its size, then what has traded. `named` as in work_out_terms.
    std::size_t consume_matched_request(
        NativeStrategyHost& engine, const native_order::RequestHandle& handle,
        const native_order::EvaluationContext& evaluation, double raw_price,
        double default_resolved_price,
        native_order::NativeCandidatePriceKind price_kind,
        NativeCurrentPriceRule price_rule, bool shared_cursor_collision,
        NativeOrderLink::Delivery& traded,
        std::shared_ptr<const native_order::LiveRequest>& held,
        const NativeOrderLink::Take& take, const native_order::ExecutionTerms* named = nullptr);
    std::size_t finish_without_fill(
        NativeStrategyHost&, const native_order::RequestHandle&, const native_order::EvaluationContext&,
        std::optional<native_order::MatchRejectReason>, std::optional<native_order::ExecutionTerms> = {});
    // The same for a turn that has come to its fill. Few turns end so, and their way stands
    // apart from that of a fill.
    [[gnu::noinline, gnu::cold]] std::size_t end_turn(
        NativeStrategyHost&, const native_order::RequestHandle&, const native_order::EvaluationContext&,
        std::optional<native_order::MatchRejectReason>,
        const std::optional<native_order::ExecutionTerms>& attempted = {});
    // A stage that isn't ready is a broken book, price or accounting, and stops the run.
    [[gnu::noinline, gnu::cold]] std::size_t stop_fill(
        NativeStrategyHost&, std::uint64_t ordinal, execution::Status, const char* text);
    std::size_t terminal_from_history(
        NativeStrategyHost& engine, const native_order::RequestHandle& cause_handle,
        const native_order::EvaluationContext& evaluation);
    // That row for the program that asked for the execution.
    NativeCurrentExecutionResult current_outcome(std::size_t row);
    // A fill where the journal keeps it, for the run itself. The next row can move it.
    const native_order::ExecutionAppliedEvent& fill_at(std::size_t row) const;
    // Writes the end of an order and of those that wait for it. `alone`: the machine still
    // holds it. A call for many orders has taken all of them out of the machine before.
    native_order::CancelResult cancel_request(NativeStrategyHost&, const native_order::RequestHandle&, bool alone);
    // Puts the place and the price of a fill into the view that a program gets of it.
    // The rest of the view is the clock that is presented around the fill.
    void anchor_execution(NativeCurrentPointView& view, const native_order::MatchCursor& cursor,
                          double resolved, uint64_t ordinal) const;
    // The same bar, seen from another place of it.
    void move_context(NativeDecisionContext& context, const NativeCoordinate& to,
                      std::int64_t floor_ms) const;
    // The whole point of a notice, for who asks. A program that hears of a step where that ends stands
    // at the price there.
    NativeCurrentPointView shown_point(const AppliedNotification& notice) const;
    // The run's limits read the equity, a row that is `kept` has both numbers. Where neither
    // is there they can be anything. `closes`: the fill has closed units.
    void record_execution_account(
        const NativeStrategyHost& engine, std::uint64_t ordinal, std::int64_t effective_time_ms,
        double marked_equity, double signed_units, bool kept, bool closes);
    // Room for one more notice, ahead of the fill. True if those in memory have gone to the file.
    bool prepare_notice();
    // The notice of the fill at `row` of the journal, made where it waits. `full`: the notices in
    // memory have gone to the file ahead of the fill (NativeRowPrefix::prepare).
    AppliedNotification& enqueue_applied_notification(std::size_t row, uint64_t ordinal,
                                                      const native_order::MatchCursor& cursor,
                                                      double price, bool full);
    // The FIFO holds each fill until its price's print ends. The last one of a
    // stop is the cause of that stop's calculation.
    using FillReceipt = std::optional<native_order::ExecutionAppliedEvent>;
    // For a program, which gets it while the journal takes more rows: a receipt, or a room that
    // nobody clears.
    template<class Copy>
    const native_order::ExecutionAppliedEvent& copy_fill(std::size_t row, Copy& copy);
    inline void prepare_fill(const AppliedNotification&);
    // Gets the notices from this one on ready. Mostly there is none.
    inline void finish_turn(std::size_t first);
    // Every queued notice in the order of the fills, each with its calculation
    // if the run asks for one, and those of what their hooks trade behind them.
    void notify_applied(NativeStrategyHost&, std::size_t prepared = 0);
    inline std::size_t notification_count() const noexcept;
    // Has an order traded at this price?
    bool traded_here() const noexcept { return fill_passed_ || !applied_notifications_.empty(); }
    // The newest of its fills. Behind one that waits all of them do.
    const AppliedNotification& last_fill() const noexcept {
        return applied_notifications_.empty() ? *passed_fill_ : applied_notifications_.back();
    }
    // The newest notice stays in memory, so an empty queue has none on disk.
    void drain_applied_notifications(NativeStrategyHost& engine) {
        if (!applied_notifications_.empty() || !point_guards_) drain_queued_notifications(engine);
    }
    void drain_queued_notifications(NativeStrategyHost& engine);
    void calculate_after_fill(NativeStrategyHost&, const NativeCurrentPointView&,
                              const native_order::ExecutionAppliedEvent&);
    // One calculation for all the fills of a stop, if the run asks for it.
    void calculate_at_stop(NativeStrategyHost&, const NativeDriverPoint&, const FillReceipt& last);
    // The end of a price, once: the account's look, then for a price that
    // traded its hook and what that hook trades. The account looks at every
    // halt, and on the way at the price of the last fill. `looked`: it has looked
    // here ahead of the last turns, and this was the answer of look_at_point().
    void finish_fill_print(NativeStrategyHost& engine, FillReceipt* last = nullptr,
                           const NativeDriverPoint* halt = nullptr, std::optional<bool> looked = {});
    inline void release_fill_print(FillReceipt* last = nullptr);
    inline void invoke_print_end(NativeStrategyHost& engine);
    void call_print_end(NativeStrategyHost& engine);
    // A fill that nobody hears of leaves what an empty hook would. False if it
    // asks for more than that: a margin call, or rows that the host removed.
    inline bool pass_unheard(NativeStrategyHost&, const AppliedNotification&, bool prepared);
    // The same for all `count` that are ready and in memory. False if one is left to tell.
    inline bool pass_ready(NativeStrategyHost&, std::size_t count);
    // A fill that somebody hears of, and the calculation behind it.
    void tell_applied(NativeStrategyHost&, std::size_t i, bool prepared);
    // A notice that has left memory, read back into a copy.
    [[gnu::cold]] AppliedNotification stored_notice(std::size_t i) const;
    void deliver_margin(NativeStrategyHost&, const AppliedNotification&);
    // At the point that is shown around fill number `ordinal`.
    template<class Action>
    void invoke_applied_callback(NativeStrategyHost&, const NativeCurrentPointView& point,
                                 uint64_t ordinal, const Action&);
    void finish_callback(NativeStrategyHost& engine, uint64_t ordinal);
    struct ScriptBucket {
        int64_t key = 0;
        native_calendar::NativeInterval interval{};
        Bar agg{};
        bool has_data = false;
        int64_t first_open_ms = 0;
        int64_t first_source_time_ms = 0;
        int64_t latest_close_ms = 0;
        int script_index = 0;
        int first_index = 0;
        int last_index = 0;
        bool sealed = false;
        // False once a tick has contributed. Seal then
        // calculates without replaying modeled OHLC matching/excursion.
        bool modeled_ohlc = true;
    };

    // One declared higher-timeframe series, live for the length of a run.
    // The evaluator itself lives in NativeStrategyHost::security_eval_states_
    // under `sec_id`; this is the consumer's own delivery bookkeeping.
    struct TimeframeSubscription {
        std::size_t index = 0;   // NativeRunSpec::subscriptions index
        int sec_id = 0;
        native_calendar::Timeframe tf{};
        // The declared literal, kept so a later begin can recognize the
        // evaluator states this consumer registered before erasing them.
        std::string tf_literal;
        bool lookahead = false;
        // barmerge.gaps_on: clear `latest` on every accepted input this
        // series delivers nothing on. Off by default, and off is the whole
        // established surface.
        bool gaps = false;
        // NativeSeriesSource::AuxiliaryFeed: the series is built from the
        // run's auxiliary feed, and `auxiliary_cursor` is the first feed bar
        // it has not consumed. False, and the cursor inert, for every series
        // built from the input, which is the whole established surface.
        bool auxiliary = false;
        std::size_t auxiliary_cursor = 0;
        // NativeSeriesSource::InstrumentFeed: the series reads
        // NativeRunSpec::instrument_feeds[instrument_feed] bar for bar, and
        // `instrument_cursor` is the first feed bar not yet handed over. It
        // has no evaluator state (sec_id -1) and no bucket: the feed's bars
        // are delivered as they are. False, and both inert, for every other
        // series, which is the whole established surface.
        bool instrument = false;
        std::size_t instrument_feed = 0;
        std::size_t instrument_cursor = 0;
        // The latest delivered bucket, what native_series_bar() answers.
        std::optional<Bar> latest;
        // lookahead_off: the bucket being accumulated. -1 until an input
        // opens one.
        int bucket_first_index = -1;
        std::int64_t bucket_first_ms = 0;
        // How far the inputs to come only join that bucket, by the last whole
        // step. A spilled row doesn't carry it, and its next input asks again.
        MergeRange merges;
        // lookahead_on: the whole series is resolved at begin over the
        // historical input (a stream's is its warmup), each bucket keyed to
        // the input index it is delivered on. So many of them are delivered.
        std::size_t projected_cursor = 0;
    };

    enum class InputContribution : std::uint8_t {
        ConfirmedBar = 0,
        ObservedTickSlot = 1,
        QuietCarried = 2,
    };

    enum class InputMode : std::uint8_t {
        Unselected = 0,
        ConfirmedBars = 1,
        ObservedTicks = 2,
    };

    enum class CallbackPhase : std::uint8_t {
        None = 0,
        PreOpen = 1,
        Bar = 2,
        Applied = 3,
        Tick = 4,
    };

    // Who has to hear that the program asks the engine for something.
    enum class Watch : std::uint8_t {
        None, // nobody
        Owed, // a stretch: it writes down what its bars owe first
        Rest  // the same, but behind an order: the numbers of the bar under way stand already
    };
    // How far a confirmed bar goes. The last two are there to hold against them what is
    // written down of a quiet bar (Stretch::prove).
    enum class Walk : std::uint8_t {
        Whole,
        Alone,       // at an opening that only the orders hear of (walk_alone)
        ToRest,      // up to the first of its prices from which on nothing can happen
        ToOpening,   // up to the program's call at the opening, which is running already
        FromOpening, // on from there, when the program is back
        ToCall,      // up to its call at the close, which is running already
        Again        // all but its calls and the curve's point: they have had the bar
    };
    bool stops_at_call() const noexcept {
        return walk_ == Walk::ToRest || walk_ == Walk::ToOpening || walk_ == Walk::ToCall;
    }

    struct AppendDigest {
        uint64_t h = 1469598103934665603ULL;
        uint64_t count = 0;
        void reset() noexcept {
            h = 1469598103934665603ULL;
            count = 0;
        }
    };

    // Where the run stands on its calendar: the two intervals asked for last,
    // each with the stretch of bars alike that it belongs to, so that the next
    // bar's is an addition and not a question. It is the consumer's own, not
    // the thread's: two engines on one thread have calendars of their own. It
    // follows from the calendar and is never folded. Whoever rebuilds what the
    // answers came from clears it.
    struct RunClock {
        native_calendar::IntervalStretch input, script;
        // The script's answer before that one. An installed partition or clocks
        // that don't divide answer for one instant at a time, and a bar asks for
        // its own again after a look at the next one.
        native_calendar::IntervalStretch script_before;
        // An unbroken traded part of one session day. A bar between two others
        // in it neither opens nor closes the day (present_session_day).
        std::int64_t traded_from_ms = 0, traded_until_ms = 0;
        // How many questions went past the answers above: a cost reading.
        std::uint64_t asked = 0;
        // Unused. It keeps the members behind the clock where the live runner
        // reads them.
        std::int64_t spare[1]{};
        void clear() noexcept { *this = RunClock{}; }
    };

    bool failed() const noexcept;
    bool recoverable_abort() const noexcept;
    RunFailureValue recorded_cause(const NativeStrategyHost& engine) const;
    // A run fails once at most. What leads to these calls stands apart from the
    // code that every bar runs through.
    [[gnu::cold]] void latch_failure(NativeFailure failure) noexcept;
    [[gnu::cold]] void fail(NativeStrategyHost& engine, NativeFailure failure) noexcept;
    // Every failure text is written with its code (run_failure.hpp): a literal
    // refusal names its code at the call (engine_invariant unless said
    // otherwise), an exception is classified, a catch (...) is
    // engine_unclassified_error, and clearing the text clears the code.
    [[gnu::cold]] void render(NativeStrategyHost& engine, const char* text,
                              RunFailureCode code = RunFailureCode::engine_invariant,
                              const RunFailureArgs& args = {}) const;
    [[gnu::cold]] void render_exception(NativeStrategyHost& engine, const std::exception& error) const;
    [[gnu::cold]] void render_unclassified(NativeStrategyHost& engine, const char* text) const;
    void clear_rendered(NativeStrategyHost& engine) const noexcept;
    // The code, canonical arguments and text last rendered: presentation
    // state beside last_error_, never hashed and never read by a decision.
    struct RunFailureRecord : private detail::TextOwner {
        RunFailureCode code = RunFailureCode::none;
        std::shared_ptr<const std::string> args;
        std::string text;
        void remember(const std::string& error) {
            // Even if copying the mirror fails, the engine already owns
            // the new error and the old mirror still owns its buffer.
            set_text_bytes(detail::string_bytes(error) + detail::string_bytes(text));
            text = error;
            set_text_bytes(detail::string_bytes(error) + detail::string_bytes(text));
        }
        void release_text() noexcept {
            std::string().swap(text);
            set_text_bytes(0);
        }
    };
    mutable RunFailureRecord run_failure_;
    // Presentation/setup transport only, never broker or continuation state.
    // Cleared when prepare_public_begin refuses the next attempt, leaving its
    // status, code and text available until the following run's normal reset.
    bool setup_failure_pending_ = false;
    void store_rendered(NativeStrategyHost& engine, const char* text, RunFailureValue value) const;
    // The running spec while the run runs (cache_running_policy), else the
    // lifecycle probe: inline, so the per-point reads of the spec below cost
    // a load, not a call.
    const NativeRunSpec* spec_ptr() const {
        return running_spec_ ? running_spec_ : lifecycle_spec();
    }
    const NativeRunSpec* lifecycle_spec() const;
    bool commands_allowed() const;
    int latest_script_index() const noexcept {
        return script_.has_data ? script_.script_index : std::max(0, next_script_index_ - 1);
    }
    // A command takes both coordinates from the same decision. Between
    // callbacks it belongs to the latest input accepted by the running book.
    std::pair<int64_t, int> current_decision() const noexcept {
        if (!current_frame_) return {decision_floor_ms_, latest_script_index()};
        const auto& at = current_frame_->point.decision.coordinate;
        return {at.effective_time_ms, at.interval_index};
    }
    bool timeframe_args_ok(const std::string& input_tf, const std::string& script_tf) const;
    // The label policy: the running run's cached answers inline, the spec's
    // otherwise (cache_running_policy).
    bool has_undetected_timeframe() const noexcept {
        return running_spec_ ? running_undetected_ : spec_undetected_timeframe();
    }
    bool legacy_tolerant_slot_labels() const noexcept {
        return running_spec_ ? running_tolerant_labels_ : spec_tolerant_slot_labels();
    }
    bool uses_raw_label_partition() const noexcept {
        return running_spec_ ? running_raw_labels_ : spec_raw_label_partition();
    }
    bool spec_undetected_timeframe() const noexcept;
    bool spec_tolerant_slot_labels() const noexcept;
    bool spec_raw_label_partition() const noexcept;
    static native_calendar::NativeInterval timestamp_partition(std::int64_t timestamp) noexcept {
        // No duration is available in this state. Each boundary is the
        // current bar timestamp, so no inferred aggregation or clock grid is
        // introduced.
        return {timestamp, timestamp, timestamp, timestamp, timestamp};
    }
    // Writes the interval of an instant where it is wanted: the clock's answer
    // when it holds the instant, a raw partition, else a resolution -- inline
    // up to the last. False when there is none; `out` then stays as it is.
    [[gnu::always_inline]]
    bool read_input_interval(std::int64_t timestamp, native_calendar::NativeInterval& out) const {
        if (clock_.input.holds(timestamp)) {
            out = clock_.input.at(timestamp);
        } else if (uses_raw_label_partition()) {
            out = timestamp_partition(timestamp);
        } else {
            const auto resolved = input_interval_resolved(timestamp);
            if (!resolved) return false;
            out = *resolved;
        }
        return true;
    }
    [[gnu::always_inline]]
    bool read_script_interval(std::int64_t timestamp, native_calendar::NativeInterval& out) const {
        if (clock_.script.holds(timestamp)) {
            out = clock_.script.at(timestamp);
        } else if (uses_raw_label_partition()) {
            out = timestamp_partition(timestamp);
        } else {
            const auto resolved = script_interval_resolved(timestamp);
            if (!resolved) return false;
            out = *resolved;
        }
        return true;
    }
    std::optional<native_calendar::NativeInterval> input_interval_at(std::int64_t timestamp) const {
        native_calendar::NativeInterval interval;
        if (!read_input_interval(timestamp, interval)) return std::nullopt;
        return interval;
    }
    std::optional<native_calendar::NativeInterval> completion_input_interval(
        const native_calendar::NativeInterval& interval) const {
        const auto stamp = interval.open_ms;
        if (!uses_raw_label_partition() || interval.eligible_open_ms != stamp
            || interval.last_traded_close_ms != stamp
            || interval.next_period_open_ms != stamp
            || interval.next_input_open_ms != stamp) return interval;
        if (has_undetected_timeframe()) return std::nullopt;
        if (const auto early = early_input_at(stamp)) return early;
        const auto resolved = native_calendar::interval_containing(
            calendar_, input_tf_, day_label_origin(stamp), calendar_memo_);
        // A raw out-of-session label has no positive completion span. Leave
        // its established transport intact without inventing one or aborting.
        if (!resolved || resolved->last_traded_close_ms <= stamp
            || resolved->next_period_open_ms <= stamp) return std::nullopt;
        return resolved;
    }
    std::optional<native_calendar::NativeInterval> script_interval_at(std::int64_t timestamp) const {
        native_calendar::NativeInterval interval;
        if (!read_script_interval(timestamp, interval)) return std::nullopt;
        return interval;
    }
    std::optional<native_calendar::NativeInterval> input_interval_resolved(
        std::int64_t timestamp) const;
    std::optional<native_calendar::NativeInterval> script_interval_resolved(
        std::int64_t timestamp) const;
    // Keeps to the instants around `at` that no label of day_labels_ stands for.
    void end_at_labels(std::int64_t at, native_calendar::IntervalStretch& answer) const;
    // Where a program's input is a day, a week or a month: `slot`, the calendar's own
    // for an input or a print at `at`, opens on the evening that trades before a
    // Monday (native_calendar::open_with_input). True until that input is in.
    bool open_input_slot(std::int64_t at, native_calendar::NativeInterval& slot) const;
    // The bar of a chart of days or longer that holds an input within the day at `at`, or the bar of weeks or
    // months that holds a row of a day, where the trading dates or the lists tell when it opens. Nothing on
    // other charts and for the bars of the usual hours.
    std::optional<native_calendar::PeriodBounds> counted_chart_bar(std::int64_t at) const;
    // Such a bar can open inside `cell`, the one that the usual hours give an input or a print at `at`: the
    // input opens with it then (native_calendar::opened_with_bar). True where that moves the opening.
    bool open_with_chart_bar(std::int64_t at, native_calendar::NativeInterval& cell) const;
    // The chart's own bars or the installed daily feed date the script's D bars
    // (prepare_day_labels, native_execution_consumer.cpp): per bar a stamp
    // labels, the bar's calendar open and that stamp, ascending in both. A bar of
    // several days made from smaller ones has a label when its first days do not
    // trade, and a bar made from smaller ones when its first day begins on a later
    // evening than the hours say. Empty -- every label the calendar's -- in every other run. Derived
    // from the bars at begin and as a live bar opens, never folded, as the feed
    // store's own period stamps are not.
    DayLabels day_labels_;
    // The first row of a day or longer that has shown on which evening the market opens a Monday
    // (native_calendar::shown_evening): one of a live run's history, or else of its live rows. A
    // week whose Monday has no row opens by it. Derived as the labels are, never folded.
    std::optional<std::int64_t> shown_evening_;
    // The chart's bars that opened with trading on a day off that the run lists, and those of
    // several dates that end with such days: when each one opens and when the next one does
    // (native_calendar::early_days). A backtest reads the openings from its bars at the begin,
    // a live run also from the first bar or trade of such a day. Empty in every other run.
    // Derived, never folded.
    native_calendar::EarlyDays early_days_;
    std::optional<native_calendar::NativeInterval> early_day_at(std::int64_t at) const {
        if (early_days_.empty() || script_period_.source) return std::nullopt;
        return native_calendar::early_day(calendar_, script_tf_, input_tf_, early_days_, at, calendar_memo_);
    }
    // Whether one of them opens there. It shows that time by itself, and the calendar's bar that a label
    // would give the same time is none of the chart's.
    bool early_day_opens(std::int64_t at) const {
        const auto day = early_day_at(at);
        return day && day->open_ms == at;
    }
    // Takes such labels out.
    void drop_early_labels(DayLabels& labels) const;
    // The same for an input as long as the chart's bars. The time of its first trade says that
    // it opens so, and the time of a week's or a month's own bar does, too.
    std::optional<native_calendar::NativeInterval> early_input_at(std::int64_t at) const;
    struct ScriptPeriod {
        std::shared_ptr<TimeframeAggregator::PeriodSource> source;
        std::int64_t first_ms = 0;
        std::int64_t last_ms = 0;
        std::uint64_t digest = 0;
    } script_period_;
    bool batch_script_tail_ = false;
    // Whether early_days_ has the dates that the hours leave out (join_nights, set_trading_days). A
    // live run looks for them in its bars then.
    bool left_out_dates_ = false;
    int batch_inputs_ = -1;  // every one that was handed in
    int batch_inputs(int n) const noexcept { return batch_inputs_ < 0 ? n : std::min(n, batch_inputs_); }
    void prepare_day_labels(const NativeStrategyHost& engine, const Bar* input_bars, int n_input);
    // The label of a live chart bar that the input at `input_ms` opens. Asked
    // before the first lookup of that bar, so its label never moves.
    void label_live_bar(std::int64_t input_ms);
    void end_forming_day(std::int64_t at);
    std::int64_t calendar_open_for(std::int64_t label) const;
    // The instant a lookup by `timestamp` reads the calendar at: a label a
    // stamp moved before its bar's calendar open names that bar, so it reads
    // at the bar's open, and so does an input bar of days, weeks or months with
    // the usual opening of a date that has hours of its own; every other
    // instant is itself.
    std::int64_t day_label_origin(std::int64_t timestamp) const;
    bool validate_undetected_begin(NativeStrategyHost& engine, const NativeBeginArgs& args);
    bool apply_spec(NativeStrategyHost& engine, const NativeRunSpec& spec);
    NativeSetupResult configure_spec(NativeStrategyHost& engine, const NativeRunSpec* borrowed,
                                     NativeRunSpec* owned, std::shared_ptr<NativeRunSpec> shared = {});
    bool projection_ok(const NativeStrategyHost& engine) const;
    // The string equality projection_ok compares with (internal::same_text),
    // for tests/test_native_projection_compare.cpp to hold against
    // std::string's own.
    static bool same_bytes(const std::string& a, const std::string& b) noexcept;
    bool begin_ready(NativeStrategyHost& engine, NativeRunPhase phase, int64_t initial_floor_ms);
    class AttemptScope {  // opened first by every public run / stream_begin call
        NativeExecutionConsumer& c_; const bool nested_; const bool over_live_;
    public:
        explicit AttemptScope(NativeExecutionConsumer& c) noexcept;
        ~AttemptScope();
    };
    bool prepare_public_begin(NativeStrategyHost& engine, const NativeBeginArgs& args);
    bool apply_staged_ingress(NativeStrategyHost& engine);
    bool refuse_mixed_input_mode(NativeStrategyHost& engine, InputMode requested);
    void select_input_mode(InputMode requested);
    // How late it is by the caller's last word. One that came while a row waits stands with that row alone (LateRows).
    int64_t told_until() const { return late_rows_.held ? late_rows_.told_ms : told_ms_.value_or(decision_floor_ms_); }
    // Until when nothing traded, if the caller has said so since the last input.
    int64_t quiet_until() const noexcept {
        return time_said_ ? told_until() : std::numeric_limits<int64_t>::min();
    }
    bool admit_public_begin(NativeStrategyHost& engine, const char* not_ready_text);
    bool admit_public_stream_input(NativeStrategyHost& engine, NativeFailureOperation operation);
    bool admit_stream_bar(NativeStrategyHost& engine);
    bool preflight_bars(NativeStrategyHost& engine, const Bar* bars, int n, bool stream,
                        bool preserve_status = false);
    bool preflight_intrabar_path(NativeStrategyHost& engine);
    void pump_batch(NativeStrategyHost& engine, const Bar* bars, int n);
    int script_index_for_input(const native_calendar::NativeInterval& interval) const noexcept;
    bool consume_confirmed_input(NativeStrategyHost& engine, const Bar& bar, int index, bool last);
    // Where a run that folds its metrics bar by bar has stopped if it ends inside this input.
    static void note_stop(NativeStrategyHost& engine, int input) noexcept;
    // Quiet bars that nobody has asked about, one behind the other. On each of them the
    // program gets its call. What else a bar leaves follows from the last of them and from how
    // many there were: it is owed, and written down once, before somebody looks or when their
    // run ends. The curve gets its points in one go as well, and a program that reads it in its
    // call finds those of the bars before. Without points the run's extremes take the closes so.
    struct Stretch;
    class WalkScope {
    public:
        WalkScope(NativeExecutionConsumer& consumer, Walk walk) noexcept : consumer_(consumer) {
            consumer.walk_ = walk;
        }
        ~WalkScope() { consumer_.walk_ = Walk::Whole; }
        WalkScope(const WalkScope&) = delete;
        WalkScope& operator=(const WalkScope&) = delete;

    private:
        NativeExecutionConsumer& consumer_;
    };
    // Can bars of this run go by at all? That follows from how it was set up, so it is asked
    // once.
    bool lets_bars_by(const NativeStrategyHost& engine) const;
    // Do all its series take each bar out of its inputs, when that bar is over? Then most inputs
    // only join them.
    bool lets_series_by(const NativeStrategyHost& engine) const;
    // Such an input. It leaves what the ordinary way would (feed_aggregated_subscription).
    void join_series(NativeStrategyHost& engine, const Bar& bar);
    // Does somebody look at every bar, or at every price? The program can begin and end that in
    // a call.
    bool watched(const NativeStrategyHost& engine) const;
    // The one rule for the bar behind the last one, whether it begins a stretch or comes behind
    // a bar in which the program asked for something. Everything that ends a stretch stands in it:
    // the bar has to follow in the same part of the day, nobody may look at every bar, and if an
    // order can trade on it, it is walked. A question that no quiet bar moves (Unmoved) ends
    // nothing, and neither do orders that the program sends, moves or takes back (ordered). If the
    // bar goes by, `band` holds those behind it that are quiet as well.
    struct Ahead;
    struct QuietBand;
    enum class NextBar : std::uint8_t { Ends, Walks, GoesBy };
    NextBar next_bar(NativeStrategyHost& engine, const Ahead& ahead, int next, QuietBand& band);
    // The part of it that is left behind a bar that went by itself: does that one follow, and do
    // the orders let it by?
    NextBar follows(NativeStrategyHost& engine, const Ahead& ahead, int next, QuietBand& band);
    // Does the host mark the points of the curve inside its own calls?
    bool marks_itself() const {
        return spec_ptr()->report_policy == NativeReportPolicy::KernelRecordedAtHostMarks;
    }
    // Or does each calculation have one, with a digest? A host with a curve of its own has neither.
    bool records_points() const {
        return spec_ptr()->report_policy == NativeReportPolicy::KernelRecorded;
    }
    // Such a host can also append directly during its callback. Its last point stays editable,
    // and completed batches are sealed.
    void seal_own_rows(NativeStrategyHost& engine) {
        auto& rows = row_stores();
        if (engine.equity_curve_.capacity() <= rows.equity.capacity(rows.bytes)) return;
        rows.equity.trim(engine.equity_curve_.points_, rows.bytes, engine.report_scratch_directory(),
                         engine.scratch_io_policy_for_run());
    }
    // Is that bar a quiet one, whatever the program did at the last? On a yes the closes that
    // wait for their lots have met them, as at its opening, so it has to go by. `band` holds the
    // bars behind it that are quiet as well, and the next question needs less with it. On a no
    // nothing else has changed. `logged`: each price has a row in the run's log.
    bool begin_stretch(NativeStrategyHost& engine, const Bar& bar, bool logged, QuietBand& band);
    // Goes on from bar `i` up to the last one of this part of the day, and leaves it there. The
    // quiet bars go by, the others are walked. False if the run is over.
    bool pass_stretch(NativeStrategyHost& engine, const Bar* bars, int n, int& i);
    // Where several inputs make the script's bar: puts in all from `i` on that have one behind
    // them that doesn't end it either. High, low and volume are all that such an input leaves,
    // for the one behind it goes the ordinary way and sets the rest. Returns that one.
    int lengthen_bar(NativeStrategyHost& engine, const Bar* bars, int last, int i);
    // Its bars up to one in which the program asks for something, with that one's end. The first
    // is quiet, at least from one of its prices on, and the others while the stretch's band holds
    // them.
    void pass_bars(Stretch&);
    // The next bar isn't quiet. It is walked up to the price from which on it is, or to its end.
    // True if its rest goes by with the bars behind it.
    bool walk_bar(Stretch&);
    // It is accepted for that, for whoever asks on the way.
    void accept_bar(Stretch&);
    // Can nobody be called on the way but the orders? So it is where the program has none of the
    // hooks that come there and calculates at the close alone. The account asks for nothing but the
    // price either, unless a list has other rates or it looks where a step ends
    // (NativeOrderRules::fills_told_at_next_price), and no price of the bar reaches a limit of the
    // run. Then the bar is accepted by what is written down of its rest (walk_alone).
    bool plays_alone(const NativeStrategyHost& engine, const Bar& bar) const;
    // The same from inside the loop, behind a bar with orders alone in its call. That bar and those
    // before it can leave less behind them: the walk writes the rest anew.
    bool walk_on(Stretch&);
    void leave_counts_behind(Stretch&);
    // A bar is accepted, and it makes the script's bar alone.
    void take_in(const Bar&, std::int64_t open, std::int64_t close, int script_index, int input_index);
    // Writes down what the bars owe that are over.
    void settle_stretch(Stretch&);
    // So many quiet bars go by at once, and the last of them stands where the program is
    // called. All that their ways leave follows from that bar, from the context of the bar
    // before them and from how far the price went. Of the first so many prices can be over.
    void pass_quiet_bars(NativeStrategyHost&, const Bar& last, std::uint64_t bars, double low, double high,
                         std::size_t over);
    // Its three parts: the numbers, with the decision that belongs to the call; what nobody needs
    // for an order; and the prices, which the lots have seen all, the orders and the account the
    // last of. That one gets the number and the time that the first part has left.
    void take_numbers(const Bar& last, std::uint64_t bars, std::size_t over);
    // With the numbers go the rows of a run that keeps every event, one for each of these prices.
    void log_prices(const Bar& last, std::uint64_t bars, std::size_t over);
    void take_rest(const Bar& last, std::uint64_t bars, std::size_t over);
    void count_prices(std::uint64_t bars, std::size_t over);
    void pass_prices(NativeStrategyHost&, double last, std::uint64_t prices, double low, double high);
    void show_quietly();
    // And where the orders have a round on the close: those of so many bars, whose calls are over.
    void pass_rounds(NativeStrategyHost&, const Bar& last, std::uint64_t bars);
    // Brings the bar under way up to the program's call.
    void stand_at_call(Stretch&);
    // What the bars up to there leave behind the last point of the curve.
    void leave_quiet_bars(Stretch&, int behind);
    // The same with all else that they owe, where each had an order in its call: the numbers and
    // the prices of these stand.
    void leave_rest_behind(Stretch&, int behind);
    // The program's first word in its call is an order. Can the bar do with its numbers and prices?
    bool lets_order_by(const Stretch&) const;
    void stand_for_order(Stretch&);
    bool stands_for_order() const noexcept;
    // Somebody asks for something else behind the order, and the rest is written down too, with
    // that of the bars before.
    void stand_behind_order(Stretch&);
    void stand_rest(Stretch&);
    // Nobody does, and the call is over. The next bar can have other orders, so this one leaves
    // its digest, and the rows of its orders go. The rest stays owed.
    void end_orders(Stretch&);
    // Somebody asks, or an order is sent, and what bars owe is written down as far as that needs it.
    void settle_for_question(bool order) noexcept;
    // A bar that stands there ends like every other: what follows its call, with the turn of an order
    // of the account that the call has left waiting, and then the bar.
    void end_standing_call(Stretch&);
    void end_standing_bar(Stretch&);
    // The same from the call at the opening on, with the one at the close still ahead.
    void go_on_from_opening(Stretch&);
    std::uint64_t opening_number() const noexcept; // of the bar that stands at its opening
    std::size_t prices_over(int input) const noexcept; // of the bar a stretch walked up to one of them
    void leave_standing_bar(Stretch&);
    // Whoever reads these past bound() finds the program inside its call, at this point.
    void stand_inside(const NativeCurrentPointView* called) noexcept {
        called_ = called;
        processing_input_ = in_callback_ = called != nullptr;
        callback_phase_ = called ? CallbackPhase::Bar : CallbackPhase::None;
    }
    // A stream's bar has to follow the last one, first by its label alone, then
    // by the last one's interval. Both refuse the bar and answer false when it
    // doesn't.
    bool admit_stream_label(NativeStrategyHost& engine, const Bar& bar,
                            std::optional<std::int64_t>& calendar_successor);
    bool admit_stream_interval(NativeStrategyHost& engine, const Bar& bar,
                               std::optional<std::int64_t> calendar_successor);
    // `script_slot`: the script interval at the input's open, if it is known. `next`: the open of
    // the next input, where a trade has begun that one already.
    bool contribute_input(NativeStrategyHost& engine, const Bar& bar,
                          const native_calendar::NativeInterval& interval,
                          int index, InputContribution kind,
                          const native_calendar::NativeInterval* script_slot = nullptr,
                          std::optional<std::int64_t> next = std::nullopt);
    // Behind the early close of a date, or Friday's if a weekend trades, an input can come whose script bar has been
    // calculated already. It lies in none. The history of the inputs, the hook and the series have it as ever.
    bool pass_input(NativeStrategyHost&, const Bar& bar, const native_calendar::NativeInterval& interval, int index);
    bool on_open_weekend(const native_calendar::NativeInterval& script, std::int64_t stamp) const;
    bool ends_trading(const NativeStrategyHost&, std::int64_t ms) const;  // as native_calendar::trading_ends_at
    // A run over all bars at once has such an input in its script bar. So a warning names the first by its time `at`.
    void name_passed_input(std::int64_t at, bool weekend = false) noexcept;
    // The same for the first bar that is stamped where trading ends, or the first trade in that minute, if nobody has
    // said that the feed sends closing prints, or where the trading day goes on behind that close. The run takes it
    // like any other one, and one over history reads it otherwise in its requests.
    void name_input_at_a_close(const NativeStrategyHost& engine, std::int64_t at);
    // Ahead of the next live bar, trade or time, at `now`: whether a closing print that the feed has announced didn't
    // come behind the newest one. It names the first of these.
    void name_missing_print(const NativeStrategyHost& engine, std::int64_t now);
    void name_live_input(const char* code, const char* hint, std::int64_t at, const double* price = nullptr) noexcept;
    // Whether trades are making such an input.
    bool forms_late(const SessionDates& trading_days) const {
        native_calendar::NativeInterval slot;
        slot.open_ms = forming_.timestamp;
        return has_forming_ && script_index_for_input(slot) < next_script_index_
            && (calendar_memo_.has_own_hours() || beside_own_hours(trading_days, slot.open_ms));
    }
    // What an input leaves behind that its script bar, if it closed one, has done with.
    bool count_input(NativeStrategyHost& engine, const Bar& bar, int index, bool quiet);
    // Declared higher-timeframe series. Every one of these is a no-op for a
    // spec whose `subscriptions` are empty, which is every source-projected
    // spec, so the adapter pays nothing and cannot observe them.
    void clear_timeframe_subscriptions(NativeStrategyHost& engine);
    bool begin_timeframe_subscriptions(NativeStrategyHost& engine, const NativeRunSpec& spec,
                                       const Bar* input_bars, int n_input, bool is_stream);
    bool project_timeframe_subscription(NativeStrategyHost& engine,
                                        TimeframeSubscription& subscription,
                                        const Bar* input_bars, int n_input);
    bool pump_timeframe_subscriptions(NativeStrategyHost& engine, const Bar& bar, int index,
                                      const native_calendar::NativeInterval& input_interval);
    bool check_fixed_subscription_input(NativeStrategyHost& engine, int index);
    // The declared auxiliary feed followed by a stream's appended bars, read
    // as one sequence. Zero / never called for a run that declares no feed.
    std::size_t auxiliary_bar_count() const noexcept;
    const Bar& auxiliary_bar(std::size_t at, Bar& transfer) const;
    // `ms`, or the day's next opening when it lies in a break. No input can
    // join a bar before then, so a bar that ends in the break is whole.
    std::int64_t reopening_from(std::int64_t ms) const;
    // How far the inputs of a series only join its bucket stands until the
    // calendar can answer otherwise. False if it can: the next input asks again.
    bool keeps_merge_ranges(NativeStrategyHost& engine);
    // All that such an input leaves at a series.
    template <typename State>
    static void join_bucket(State& state, const Bar& input) {
        ++state.feed_count;
        state.current_bar = state.aggregator.merge(input);
        state.current_sub_bar_count = state.aggregator.merged_bars();
    }
    template <typename Completed>
    bool feed_aggregated_subscription(NativeStrategyHost&, TimeframeSubscription&, int index,
                                      const Bar&, std::optional<std::int64_t> next,
                                      Completed&& completed);
    // Fold every feed bar that opened before `input_period_end_ms` into one
    // AuxiliaryFeed series and hand each completed bucket to `completed`.
    template <typename Completed>
    bool feed_auxiliary_slice(NativeStrategyHost& engine, TimeframeSubscription& subscription,
                              int index, const native_calendar::NativeInterval& input_interval,
                              Completed&& completed);
    template <typename Completed>
    bool feed_fixed_subscription(NativeStrategyHost&, TimeframeSubscription&, int index,
                                 const Bar* feed_bar, std::int64_t eligible_open_ms,
                                 std::int64_t horizon_ms,
                                 std::optional<std::int64_t> next_feed_ms, Completed&& completed);
    // A declared series is fed by accepted CONFIRMED input only, because that
    // is the only input a batch of the same bars also has. True (refused)
    // exactly when a stream that declares one is asked for tick-driven input.
    bool refuse_subscription_tick_input(NativeStrategyHost& engine);
    // FP6: a declared FX curve converts on the clock confirmed input moves.
    // True (refused) exactly when a stream that declares one is asked for
    // tick-driven input, whose hooks and partial slots read a stale clock.
    bool refuse_fx_curve_tick_input(NativeStrategyHost& engine);
    bool deliver_timeframe_bar(NativeStrategyHost& engine, TimeframeSubscription& subscription,
                               const SubscriptionBar& completed, std::int64_t first_contributing_ms,
                               std::int64_t delivered_at_ms, NativeCompletionKind completion);
    // An InstrumentFeed series: every bar of its feed visible at this input
    // (NativeInstrumentFeed's delivery rule), handed over in feed order.
    bool pump_instrument_subscription(NativeStrategyHost& engine,
                                      TimeframeSubscription& subscription, const Bar& bar,
                                      const native_calendar::NativeInterval& input_interval);
    // The host half of a delivery, shared by both series kinds: the pull
    // accessor already answers `bucket`, the callback receives it.
    bool invoke_timeframe_callback(NativeStrategyHost& engine, const Bar& bucket,
                                   const NativeTimeframeBarContext& context);
    // The lazy seal: a still-open script bucket keyed to an interval other
    // than `script_key` is sealed LazyComplete and reset. True when nothing
    // was to seal or the sealed calculation succeeded.
    bool seal_stale_script(NativeStrategyHost& engine, std::int64_t script_key) {
        return !script_.has_data || script_.sealed || script_.key == script_key
            || seal_left_open(engine);
    }
    bool seal_left_open(NativeStrategyHost& engine);
    void seal_script(NativeStrategyHost& engine, NativeCompletionKind kind);
    void close_bucket() noexcept {
        script_.sealed = true;
        script_.has_data = false;
        ++next_script_index_;
    }
    // Whether the hours and the days that the run lists leave no trading in a
    // chart bar behind `input`. `print`: the time of its only input.
    bool script_trading_ends(const native_calendar::NativeInterval& script,
                             const native_calendar::NativeInterval& input,
                             std::optional<std::int64_t> print) const;
    // The same for the bar that is still open and its last input. Without
    // `listed_days` the hours alone decide. `stamp`: of the last row, which can
    // reach behind its slot (ended_with_row).
    bool final_script_session_closed(bool listed_days = true,
                                     std::optional<std::int64_t> stamp = std::nullopt) const noexcept;
    // Whether the chart bar that holds a run's last input is calculated.
    bool last_script_runs(const native_calendar::NativeInterval& script,
                          const native_calendar::NativeInterval& input, std::int64_t stamp) const;
    // The selected window's consumption counts (pineforge/selected_window.h):
    // facts of the primary input and script callbacks that actually completed,
    // written into selected_epoch_.counts beside the two engine diagnostics they
    // mirror, and only for an admitted selected generation (an OFF handle reads
    // one flag and does nothing else). The input splits on the row's own
    // timestamp against T, the script bar on its published label against T.
    // Report bookkeeping like selected_epoch_: never hashed, never read by the
    // run, and no setter or host can reach them.
    bool selected_preroll(std::int64_t open_ms) const noexcept {
        return open_ms < selected_epoch_.admitted_window.start_ms;
    }
    void select_equity_window(NativeStrategyHost& engine, std::int64_t label) const noexcept;
    // So many bars that end with this one.
    void count_selected_input(const Bar& bar, std::uint64_t bars = 1) noexcept;
    void count_selected_script(const Bar& bar, std::int64_t label, std::uint64_t bars = 1) noexcept;
    // The accepted pre-roll horizon of a selected batch: seals the last pending
    // script bucket whose label precedes T once, from the real aggregate its own
    // inputs left (LazyComplete, the native lazy seal), and resets it. A window
    // bucket is never forced and a natural seal that already ran is never
    // repeated. True when nothing was pending or the sealed calculation
    // succeeded.
    bool complete_selected_preroll_horizon(NativeStrategyHost& engine);
    void deliver_confirmed_script(NativeStrategyHost& engine, const Bar& bar, const NativeCoordinate& base);
    // Its end behind the last price: the calculation at `close_ms`, the point of the curve and the
    // journal's rows.
    void close_confirmed(NativeStrategyHost& engine, const Bar& bar, const NativeCoordinate& base,
                         std::int64_t close_ms);
    // The end of the way to one of its prices behind the opening.
    NativeDriverPoint end_of_way(const NativeCoordinate& base, const order_machine::Machine::Prints&,
                                 std::size_t i, std::uint64_t ordinal, bool high_first,
                                 std::int64_t open_ms, std::int64_t close_ms) const;
    void deliver_intrabar_script(NativeStrategyHost& engine, const Bar& bar,
                                 const NativeCoordinate& base);
    void deliver_aggregate_calculation(NativeStrategyHost& engine, const Bar& bar,
                                       const NativeCoordinate& base);
    // Session-day facts (NativeDecisionContext, the kernel session-day integration) of the script bar
    // opening at `label`. When the script_ bucket is that bar, its input
    // indices place it in the run, and inside pump_batch its held neighbours
    // are the pumped inputs around it. A stream knows the bar before it; the
    // rest is read off the calendar's previous or next eligible input slot.
    void present_session_day(NativeDecisionContext& context, int64_t label) const {
        // A calendar bar holds whole session days. Intraday bars need a
        // traded instant before they can have either edge.
        const bool whole_days = script_tf_.is_calendar();
        context.in_session = whole_days;
        context.opens_session_day = whole_days;
        context.closes_session_day = whole_days;
        context.closes_session_day_open_ended = whole_days;
        if (whole_days) return;
        // Between two held bars in the traded part the clock knows, a bar has only
        // its session. The bar behind it is known by its first input: labels rise
        // with the inputs, so its own lies between this one and that input.
        if (pump_bars_ != nullptr && script_.has_data && script_.key == label
            && script_.first_index > 0 && pumped_last_index_ == script_.first_index - 1
            && script_.last_index + 1 < pump_n_) {
            const int64_t next_input = pump_bars_[script_.last_index + 1].timestamp;
            if (clock_.traded_from_ms <= pumped_last_label_ && pumped_last_label_ <= label
                && label <= next_input && next_input < clock_.traded_until_ms) {
                context.in_session = true;
                pumped_last_index_ = script_.last_index;
                pumped_last_label_ = label;
                return;
            }
        }
        resolve_session_day(context, label);
    }
    // The same for every other bar, from the calendar.
    void resolve_session_day(NativeDecisionContext& context, int64_t label) const;
    struct SessionPoint {
        bool in_session = false;
        int64_t origin_ms = 0;  // where its session day begins
    };
    // Through the memo of the last two instants answered (session_points_):
    // a bar's label is asked again as the next bar's "before", and the label
    // after it is the next bar's own (the reused per-pump storage).
    SessionPoint session_point(int64_t ms) const {
        for (const auto& entry : session_points_) {
            if (entry.held && entry.ms == ms) return entry.point;
        }
        return session_point_resolved(ms);
    }
    SessionPoint session_point_resolved(int64_t ms) const;
    // The session point of `ms`, or of the first eligible instant of the
    // script interval holding it when that is later (a bar opening in a
    // break): what present_session_day reads for an instant.
    SessionPoint eligible_session_point(int64_t ms) const;
    // A certified session day of calendar_
    // (native_calendar::cycle_certificate), whose instants present_session_day
    // reads off the day itself, or a stretch of instants read the exact way.
    struct CertifiedCycle {
        // [origin_ms, next_origin_ms); empty until something is read into it.
        int64_t origin_ms = 0;
        int64_t next_origin_ms = 0;
        bool certified = false;
        bool moved = false;  // as in CycleCertificate
        // native_calendar::fixed_bucket_ms(script_tf_).
        int64_t bucket_ms = 0;
        std::vector<std::pair<int64_t, int64_t>> spans;
    };
    // The certified cycle holding `ms`, or nullptr when it is not certified:
    // the entry asked last, else the last few, else a certificate.
    const CertifiedCycle* certified_cycle_of(int64_t ms) const {
        const CertifiedCycle& last = certified_cycles_[certified_cycle_last_];
        if (last.origin_ms <= ms && ms < last.next_origin_ms)
            return last.certified ? &last : nullptr;
        return certify_cycle(ms);
    }
    const CertifiedCycle* certify_cycle(int64_t ms) const;
    // The cycle alone answers for points in its spans and for cells wholly
    // outside them. A cell reaching a span defers to the exact calendar lookup.
    bool certified_point(const CertifiedCycle& cycle, int64_t ms, SessionPoint& point) const {
        for (const auto& span : cycle.spans) {
            if (span.first <= ms && ms < span.second) {
                point = {true, cycle.origin_ms};
                return true;
            }
            // A shifted grid can reach a later span only if the reopening
            // is less than one bucket away. The right edge is exclusive.
            if (ms < span.first && span.first - ms < cycle.bucket_ms
                && (cycle.moved || calendar_.has_grid_marks()))
                return false;
        }
        // Where dates are listed one by one, a session day can hold dates
        // without hours, and the grid starts again on each: only the calendar
        // knows the cell.
        if (cycle.moved || calendar_.dated() || certified_interval_meets_span(cycle, ms)) return false;
        point = {false, cycle.origin_ms};
        return true;
    }
    bool certified_interval_meets_span(const CertifiedCycle& cycle, int64_t ms) const;
    struct SessionPointMemo {
        bool held = false;
        int64_t ms = 0;
        SessionPoint point;
    };
    std::optional<int64_t> pumped_script_label(int index) const;
    int64_t calculation_time(const NativeCoordinate& base) const noexcept;
    // Report truth at the kernel's own cadence, one per script calculation.
    // Reporting-only throughout: these mark equity and synthesize report
    // rows, and never book cash, place an order or move the broker book.
    // Execution tracks account extremes and position peaks independently
    // of the policy that records the curve.
    void record_script_report_point(NativeStrategyHost& engine, int64_t script_open_ms);
    // Keeps the digest of the report point that the run stands at, for a reader.
    void keep_report_digest(NativeStrategyHost& engine);
    // Reads what that digest has left in the file. A read that fails throws.
    void settle_report_digest() const;
    // `goes_on`: this point and the last one lie in a stretch.
    bool keep_plain_point(detail::ReportDigest& digest, std::size_t deferred, bool goes_on) const noexcept;
    bool keep_limits(detail::ReportDigest& digest) const noexcept;
    bool keep_orders_as_they_are(detail::ReportDigest& digest) const noexcept;
    void record_report_point(NativeStrategyHost& engine, int64_t report_ts,
                             NativeStrategyHost::ClosingValue close, bool counts = true) const;
    // The same for a point that is one more row of the list and nothing else. False if it isn't.
    bool adds_plain_point(NativeStrategyHost& engine, int64_t report_ts,
                          NativeStrategyHost::ClosingValue close) const;
    void record_open_position_report_rows(NativeStrategyHost& engine) const;
    template<class Reserve, class Visit>
    bool merge_events_after(uint64_t after_ordinal, Reserve reserve, Visit visit) const;
    // Who goes with order_machine::Run to the prices of a bar: to those of a live one, along those
    // of a made one, through the end of any.
    struct PriceHost;
    struct LivePrice;
    struct BarPath;
    struct BarEnd;
    // The next bar of a stretch, walked for the orders alone (plays_alone). Of what a hook could
    // read there nothing is written. True if the stretch takes its rest. If not, the bar has gone
    // to its end, or the run is over.
    bool walk_alone(Stretch&, const NativeCoordinate& place);
    // Its way behind the opening, where something waits for one of the other prices. True as above.
    bool walk_corners(Stretch&, BarPath&, const NativeDriverPoint& opening);
    // Somebody comes after all. All is then as if it had been written at the opening.
    [[gnu::cold]] void make_up_opening(const Bar&, const NativeDriverPoint& opening);
    // So it is for a limit of the run that a fill at the opening has reached: its stop and its close
    // show where they come. From here on the bar is walked like any other.
    [[gnu::cold]] void hear_opening(const NativeCoordinate& at);
    // The calculation of such a bar, like every other.
    [[gnu::cold]] void end_alone(NativeStrategyHost&, const Bar&, const NativeCoordinate& place,
                                 const NativeDriverPoint& opening);
    // The account's look at a halt, or without one at the last fill's price.
    // What it has to sell it sells there at once, unless its orders wait. True if it had to. Behind a
    // live price, and where a step ends (NativeOrderRules::fills_told_at_next_price), the walk has
    // looked for those that wait, and the program only hears of the limits.
    inline bool look_at_point(NativeStrategyHost&, const NativeDriverPoint* halt);
    // The same for an account that has to look at its money, or whose orders wait.
    bool look_for_sale(NativeStrategyHost&, const NativeDriverPoint* halt, double price);
    // The order of the account that waits has its turn here, where no other has one. The answer is
    // trade_call's, or nothing if none waits.
    std::optional<bool> trade_waiting(NativeStrategyHost&, const NativeDriverPoint&, double price);
    // That turn at a price of a live bar, right behind the calculation there. The account looks at
    // the next price again.
    void trade_behind_calculation(NativeStrategyHost&, const NativeDriverPoint&);
    // The same at the close of a made bar. There the account looks once more at once, unless the
    // program has refused that order.
    void look_behind_calculation(NativeStrategyHost&, const NativeDriverPoint& round);
    // The end of a bar that single trades have made is one more price for the account. Its order that
    // waits trades there ahead of the closing calculation. Then it looks, also where none waits: an
    // order can have traded behind its look at the last trade. False: the run has failed.
    bool end_live_bar(NativeStrategyHost&, const NativeCoordinate& calculation, double price);
    // The run's limits at the same place. A run that also closes does so here, at this price, before
    // anything else can trade, unless its close waits for its turn. True if it closed: the program
    // has yet to hear of that fill. `of_account`: a look of the account, which asks for the loss of
    // a day alone (Limits::asks_prices).
    bool look_at_limits(NativeStrategyHost&, const NativeDriverPoint* halt, bool of_account = false);
    // The order of a margin call with the program's own names, if the run has some.
    native_order::Request named_sale(native_order::Request sale) const;
    // What the program answers for the terms of a call that would trade there, before the order
    // is sent: the units of the call hang on that price. Nothing: the run has failed.
    std::optional<native_order::ExecutionTerms> terms_of_call(
        NativeStrategyHost&, const native_order::MatchCursor& at, double price,
        const native_order::Request& sale);
    // The turn of the account's own order at one place, whose time, origin and phase its fill has.
    // The program has yet to hear of the fill. True if the account has to look at this price once
    // more: the order has traded, or it was too dear.
    bool trade_call(NativeStrategyHost&, const native_order::MatchCursor& at, double price,
                    const NativeOrderLink::AccountOrder& sale);
    // An order as it was looked up. It holds until the next step of the journal.
    using HeldOrder = std::shared_ptr<const native_order::LiveRequest>;
    inline HeldOrder look_up_order(const native_order::RequestHandle&);
    // Binds a close that has just met its lots to them. True if the order still stands: `row`
    // is then the order as it is. A caller that has just looked the order up hands
    // it over in `row`, any other an empty one. `ended`: none of its lots is held, so the
    // machine has ended this close, and its request ends here.
    inline bool evaluate_turn(NativeStrategyHost&, const native_order::RequestHandle&,
                              const native_order::EvaluationContext&, HeldOrder& row, bool ended = false);
    // Who records the turns at one price, or on the way to it.
    struct Turns;
    void begin_turns(Turns&); // ahead of the first of them
    // What the orders know of a way counts up to the last look at its end.
    void end_way();
    // One order's turn, with what starts in front of it.
    inline void receive_turn(Turns&, NativeOrderLink::Activations&, NativeOrderLink::Delivery&,
                             const NativeOrderLink::Take&);
    // The account's order has its turn among them. Only now is it sent, and it trades at once,
    // beside the round. The answer is trade_call's.
    bool receive_call(Turns&, const order_machine::Order&, double price);
public:
    // Behind a calculation on the way of a bar that a front end walks. The word to stop is heard
    // there, as behind a calculation of the driver, and a failure in it ends the way as well.
    void check_calculation(NativeStrategyHost& engine) {
        if (!check_abort(engine, NativeFailureOperation::Callback,
                         current_frame_.context().coordinate.ordinal)) end_round(engine);
    }
    // Tells the program something in the middle of a step of the order machine. It can read there, and
    // its commands are refused as in the middle of a turn.
    template<class Tell> void tell_inside_step(const Tell& tell) {
        struct Seal {
            bool& shut;
            const bool before;
            ~Seal() { shut = before; }
        } seal{consuming_request_, std::exchange(consuming_request_, true)};
        tell();
    }
private:
    // A failure in a turn or in what the program hears of it ends the round.
    void check_turn(const NativeStrategyHost& engine) const {
        if (failed()) end_round(engine);
    }
    [[noreturn]] [[gnu::cold]] void end_round(const NativeStrategyHost&) const;
    // The price that an order meets at a place of the path, and whether it is there for its
    // own level. `other`: the price is the level of an order before it there.
    struct Met { double price; bool own; bool other = false; };
    inline Met met_at(double place, const std::optional<double>& level, double counts_from,
                      bool le, bool crosses, bool late);
    // The same for the turn of an order at a price, with its level and the place.
    struct AtLevel { double level, place; Met met; };
    AtLevel meet_level(const Turns&, const NativeOrderLink::Delivery&, const native_order::LiveRequest*);
    // What it pays there, before the money.
    double pays_at_level(const native_order::LiveRequest&, const NativeOrderLink::Fill& quote,
                         double level, const Met& met) const;
    // The journal hears that a stop or the stop of a trail has met its level. False if the step
    // stopped the run.
    bool start_stop(Turns&, const native_order::RequestHandle&, const native_order::EvaluationContext&,
                    const NativeOrderLink::Delivery&, const HeldOrder& order, double met);
    // The trails and stop-limits that start, and the closes that meet their lots. `priced`:
    // with the turn of an order at a price.
    void start_orders(Turns&, NativeOrderLink::Activations&, bool priced = false);
    inline void deliver_turn(Turns&, const native_order::RequestHandle&, NativeOrderLink::Delivery&,
                             const NativeOrderLink::Take&, HeldOrder& order);
    // An order trades at once, starting from the price of this point. It has its turn of the
    // machine beside every round. The answer is where the journal keeps the row that ended it,
    // or `no_row`. `own` is given for the account's own order: with its highest price, and with
    // the terms that the program has named for it already.
    std::size_t trade_at_once(
        NativeStrategyHost&, const native_order::RequestHandle&, const NativeDriverPoint&,
        const native_order::EvaluationContext&, native_order::NativeCandidatePriceKind,
        NativeCurrentPriceRule, const NativeOrderLink::AccountOrder* own = nullptr);
    // The end of every bar: its closing calculation, and where the run asks for one the orders'
    // round behind it, at `time` and at a price seen at `price_time`. False if the bar went no
    // farther than the calculation.
    bool close_bar(NativeStrategyHost&, const Bar&, const NativeCoordinate& calculation,
                   int64_t time, int64_t price_time, NativePathPhase = NativePathPhase::Close);
    // Does the run ask for that round?
    bool trades_on_close() const {
        return spec_ptr()->close_execution == NativeCloseExecution::AfterCalculation;
    }
    // Four prices, or the last of them, that meet no order. None is walked; what
    // they leave together is kept once, at the last of them.
    struct QuietPiece {
        order_machine::Machine::Prints prices{};
        double rate = 0;
        double low = 0, high = 0; // of those that aren't walked
        std::int64_t last_ms = 0; // the time of the last of them
        std::size_t walked = 0; // those before it. The way departs from the last of them.
        std::size_t meet = 0; // closes that meet their lots at the first price
    };
    // Asked at the opening, before anything trades there, and behind each price that was walked.
    // The caller has laid the prices into the piece. Those before that one are over: they are
    // set to it.
    bool quiet_piece(NativeStrategyHost&, const NativeDriverPoint& from, std::int64_t last_ms,
                     std::size_t walked, QuietPiece&);
    // Behind a quiet bar: the next bars whose lowest and highest price it holds are quiet as
    // well. That is all there is to ask until somebody calls, or a bar has another rate. A run
    // with limits walks the first bar of a day (limits().until()), since a day's loss counts
    // from its opening. Of the bars before that, a look at the limits at the best of their
    // openings and closes keeps the highest equity.
    order_machine::Band quiet_band();
    // What a quiet way does at the price it departs from, which has its number. If nobody has
    // walked that price, it is the bar's opening and the first of the way. False if the run has
    // failed.
    bool begin_way(NativeStrategyHost&, const NativeDriverPoint& from, bool walked,
                   std::optional<bool> print = {});
    // Nothing can happen on the way behind this price, which was walked. In a stretch the rest of
    // the bar is owed like the bars behind it. False if it has to be written down at once.
    bool leave_rest(NativeStrategyHost&, const NativeDriverPoint& from, const QuietPiece&);
    // The same where nothing waits for a price behind this one, so that quiet_piece has nothing to
    // work out. False if something waits, or if somebody else looks at each price.
    bool leave_open_rest(NativeStrategyHost&, const NativeDriverPoint& from, std::int64_t last_ms,
                         std::size_t walked, const order_machine::Machine::Prints&);
    // The closes that wait for their lots meet them at the first price of a quiet way.
    void meet_lots(NativeStrategyHost&, const NativeDriverPoint& opening);
    // The same if the position is enough for all of them. False if it isn't: then nothing has
    // happened yet, and they need a turn.
    bool hold_lots(NativeStrategyHost&, const NativeDriverPoint& opening);
    // `print_at` makes one of the prices behind `from` a point, under the number it is given.
    // Only a log needs one.
    template<class PrintAt>
    void keep_way(NativeStrategyHost&, const NativeDriverPoint& from, const QuietPiece&,
                  std::optional<bool> print, const PrintAt& print_at);
    // Behind the orders of a price its look, that of the lots and the trails that it has moved.
    // Its end behind that is the account's look (finish_fill_print).
    inline void leave_price(NativeStrategyHost& engine, const NativeDriverPoint& point, double fx,
                            bool lots_look);
    enum class Mark { Look, Fill, OpeningFill };
    void observe_halt(NativeStrategyHost& engine, const NativeDriverPoint& point) const;
    void apply_excursion(NativeStrategyHost& engine, double price, Mark kind = Mark::Look);
    void apply_way_excursion(NativeStrategyHost& engine, double low, double high);
    // An opening at which nothing waits, at an instant that the clock holds or that is a label of
    // the feed's own. The program can have a call there, and the run's limits a look.
    bool passes_opening(const NativeStrategyHost& engine, int64_t open_ms) const noexcept {
        return projection_deferred_ && point_guards_
            && script_.has_data && applied_notifications_.empty()
            && !engine.abort_requested_.load(std::memory_order_relaxed)
            && ((clock_.input.holds(open_ms) && clock_.script.holds(open_ms))
                || uses_raw_label_partition());
    }
    // What a callback on the way of a bar finds of it but for the place. `passes`: nobody has a call
    // at its opening. `opened`: the program has had it.
    void set_labels(const Bar&, std::int64_t open_ms, bool passes, bool opened);
    // What a callback at the opening finds as its context.
    void set_opening_context(const NativeDriverPoint& point);
    // All of these answer with the number of the last call of the opening's own hook.
    std::uint64_t invoke_bar_open_callback(NativeStrategyHost& engine, const Bar& bar,
                                           const NativeDriverPoint& point);
    std::uint64_t call_bar_open_hook(NativeStrategyHost& engine, const Bar& bar,
                                     const NativeDriverPoint& point);
    std::uint64_t deliver_bar_open_checks(NativeStrategyHost& engine, const Bar& bar,
                                          const NativeDriverPoint& point) {
        return risk_limits() ? open_limited_bar(engine, bar, point)
                             : invoke_bar_open_callback(engine, bar, point);
    }
    // The opening of a run with limits: their day begins there, and they are
    // tested behind the program's call.
    std::uint64_t open_limited_bar(NativeStrategyHost& engine, const Bar& bar,
                                   const NativeDriverPoint& point);
    // L5 calculation timing. Every calculation of the run is routed through
    // invoke_recalculation, whose BarClose reason is the script bar's own
    // calculation; the default host forwarding keeps on_native_bar exactly
    // what it was. A recalculation never records a report point: only the
    // script calculation does (record_script_report_point).
    void invoke_recalculation(NativeStrategyHost& engine, const Bar& bar,
                              NativeCalculationReason reason,
                              const native_order::ExecutionAppliedEvent* cause);
    // One Tick recalculation at a modeled path point / observed print, for a
    // spec that asked for EachPoint or EachPointBeforeClose. Inert for every other spec.
    void recalculate_at_point(NativeStrategyHost& engine, const Bar& bar,
                              const NativeDriverPoint& point) {
        if (calculates_on_points() || !point_guards_)
            recalculate_at_modeled_point(engine, bar, point);
    }
    void recalculate_at_modeled_point(NativeStrategyHost& engine, const Bar& bar,
                                      const NativeDriverPoint& point);
    // What this hook trades belongs to the next stop.
    void invoke_sub_bar_callback(NativeStrategyHost& engine, const Bar& sub,
                                 const NativeDriverPoint& point, FillReceipt* last);
    // Frame bookkeeping shared by the mid-path callbacks above and by
    // invoke_applied_callback: one owning current point, one decision
    // context, and the engine's callback timestamp.
    void enter_point_frame(NativeStrategyHost& engine, const NativeCurrentPointView& point,
                           CallbackPhase phase);
    // The part of it that stays behind the call: the context and the bar's time.
    void set_point_context(NativeStrategyHost& engine, const NativeCurrentPointView& point);
    // The same at the fill of a notice.
    void set_fill_context(NativeStrategyHost& engine, const AppliedNotification& notice);
    void move_fill_context(const NativeCoordinate& to, std::int64_t floor_ms);
    NativeCurrentPointView point_frame_view(const NativeDriverPoint& point) const;
    const Bar& calculating_bar(const NativeStrategyHost& engine) const noexcept;
    NativeCalculationTrigger calculation_trigger() const noexcept {
        const auto* spec = spec_ptr();
        return spec ? spec->calculation : NativeCalculationTrigger::BarClose;
    }
    bool calculates_on(NativeCalculationTrigger event) const noexcept {
        return native_calculates_on(calculation_trigger(), event);
    }
    bool calculates_on_points() const noexcept { return native_calculates_on_points(calculation_trigger()); }
    bool recalculates_on_fills() const noexcept {
        return running() && calculates_on(NativeCalculationTrigger::EachFill);
    }
    // The lookahead-free bar so far. Folded from the modeled points as they
    // are presented, keyed by the script bar's own open so a new script bar
    // always restarts it; `volume` accrues only activity actually consumed
    // (completed lower sub-bars, observed prints).
    void note_partial_point(int64_t script_open_ms, double price, double volume_delta);
    void clear_partial() noexcept;
    // One matching point's recalculation budget. Points are identified by a
    // monotone epoch raised whenever the consumer establishes a new cursor,
    // so executions a callback drives through execute_current at that same
    // cursor spend the same budget as the matched fill that started them.
    void open_point_epoch(uint64_t points = 1) noexcept;
    bool claim_recalculation() noexcept;
    bool invoke_input_callback(NativeStrategyHost& engine, const Bar& bar,
                               const NativeInputContext& context);
    bool call_input_hook(NativeStrategyHost& engine, const Bar& bar,
                         const NativeInputContext& context);
    bool invoke_tick_callback(NativeStrategyHost& engine, const Bar& bar,
                              const NativeTickContext& context);
    void invoke_callback(NativeStrategyHost& engine, const Bar& bar, const NativeCoordinate& coordinate);
    // Where that call begins: at this price, with the orders that have been sent until then.
    void open_calculation(const NativeCoordinate& coordinate, double price);
    // The program's call at a bar's close. False if it threw.
    bool call_calculation(NativeStrategyHost& engine, const Bar& bar, uint64_t ordinal);
    void call_threw(NativeStrategyHost& engine, uint64_t ordinal, const std::exception* error,
                    const char* unclassified = "native callback exception");
    void opening_threw(NativeStrategyHost& engine, uint64_t ordinal, const std::exception* error) {
        call_threw(engine, ordinal, error, "native bar-open callback exception");
    }
    // What follows that call. `label` is the one the bar was shown under.
    void end_calculation(NativeStrategyHost& engine, const Bar& bar,
                         const NativeCoordinate& coordinate, std::int64_t label);
    // The end of a calculation that traded or whose run has limits.
    void finish_calculation(NativeStrategyHost& engine, const NativeCoordinate& coordinate, double price);
    uint64_t take_ordinal(NativeStrategyHost&) {
        const uint64_t ordinal = next_timeline_ordinal_;
        if (ordinal == 0 || ordinal == std::numeric_limits<uint64_t>::max()) exhaust_ordinals();
        ++next_timeline_ordinal_;
        return ordinal;
    }
    [[noreturn]] static void exhaust_ordinals();
    void raise_floor(int64_t t);
    native_order::DriverEligibilityClass classify_driver(
            const NativeDriverPoint& point, bool continuous) const noexcept;
    native_order::MatchCursor make_cursor(const NativeDriverPoint& point, double t) const noexcept;
    native_order::PositionIdentity read_position(const NativeStrategyHost& engine) const;
    template<class Take>
    void each_held(const NativeStrategyHost& engine, const order_machine::Scope& takes, Take take) const;
    std::vector<std::uint64_t> held_openings(const NativeStrategyHost& engine,
            const order_machine::Scope& takes, int64_t cycle) const;
    // What the receipt of a fill names as its lots.
    native_order::ExecutionScope receipt_scope(const NativeStrategyHost& engine,
            const native_order::LiveRequest& live, const order_machine::Scope& takes) const;
    native_order::OpeningObservation read_opening(
            const NativeStrategyHost& engine, const native_order::RequestHandle& opening,
            int64_t cycle) const;
    class CommandOpeningObservations;
    // When a call was made, for an order that rests or for one at market.
    std::int64_t call_time(bool rests) const;
    // The same with the script bar, before anything is known of the order.
    native_order::CommandContext call_moment(native_order::CommandSurface, bool rests) const;
    // `replaced` as for make_room.
    native_order::CommandContext make_command_context(
            const NativeStrategyHost&, const native_order::Request&, native_order::CommandSurface,
            CommandOpeningObservations&, std::optional<NativeOrderLink::Quote>&, std::uint64_t replaced = 0) const;
    // The account's rate at a price, and that of a moment.
    inline double decision_rate(const NativeCoordinate& at) const;
    double decision_rate(std::int64_t at) const;
    bool submit_account_order(NativeStrategyHost&, const native_order::Request&,
                              const NativeCoordinate&, native_order::RequestHandle&,
                              native_order::RequestOrigin);
    // An order of the account's own at a place of the path, with the point and the cursor of
    // its turn. It is younger than all that traded there, so that turn has its own number.
    struct SentOrder {
        native_order::RequestHandle handle;
        NativeDriverPoint point;
        native_order::EvaluationContext eval;
    };
    SentOrder send_account_order(NativeStrategyHost&, const native_order::Request&,
                                 const native_order::MatchCursor& at, double price,
                                 native_order::RequestOrigin);
    // An order of the account's own, traded at once at this price as a
    // program's order is inside a call: everything, or some units. Its fill,
    // if there was one, has yet to reach the program.
    FillReceipt trade_account_order(NativeStrategyHost&, const NativeCurrentPointView& point,
                                    const native_order::Request&, native_order::RequestOrigin);
    std::optional<std::size_t> record_margin_call(
        NativeStrategyHost&, const native_order::DefinitionRef& sale,
        const native_order::EventId& applied, const native_order::MatchCursor&,
        native_order::MarginCallEvent);
    // The same for the order that the account sent for missing margin, right behind its fill.
    // `equity` is the account's behind the sale, at its price.
    std::optional<std::size_t> record_margin_sale(
        NativeStrategyHost&, const native_order::DefinitionRef& sale,
        const native_order::EventId& applied, const native_order::MatchCursor&,
        const order_machine::Deal& fill, double units, double price, double equity,
        double position_before, double position_after);
    // The generic risk limits. Every one of these is inert for a spec that
    // leaves `risk` unset, which is every source-projected spec.
    [[gnu::always_inline]] const NativeRiskLimits* risk_limits() const noexcept {
        const auto* spec = spec_ptr();
        return spec && spec->risk ? &*spec->risk : nullptr;
    }
    // What has been counted for them stands with the run's other limits, beside
    // the account.
    const order_machine::Limits& limits() const { return orders_->limits_; }
    order_machine::Limits& count_limits() const { return orders_->count_limits(); }
    // Does a call get units, or does a limit that is reached leave it none?
    bool calls_have_units() const { return limits().left_to_call(false) != 0; }
    // The risk day of an instant on the spec's own basis: the session day of
    // the run's calendar, or the civil day of the all-day calendar built for
    // the spec's timezone. nullopt where the calendar has no answer, which
    // leaves the limits on the day they are already on. Every point of a script
    // bar is keyed on that bar's OWN open, so a bar never straddles two risk
    // days: its close point belongs to the day it opened in. `until` becomes the
    // first moment that can have another day, if the calendar vouches for one.
    std::optional<std::int64_t> risk_day(std::int64_t timestamp_ms, std::int64_t* until = nullptr) const;
    [[gnu::cold]] void fail_preparation(NativeStrategyHost& engine,
                                        const native_order::PreparationError& error,
                                        NativeFailureOperation operation);
    void catch_up_timeline() noexcept;
    bool install_result(NativeStrategyHost&, const native_order::InstallResult&,
                        NativeFailureOperation, uint64_t ordinal);
    template<class... Events>
    bool install_events(NativeStrategyHost&, uint64_t ordinal, Events&&...);
    // What the request core answers to one step. settle_step notes the
    // events of a step that was applied, and answers false for any other.
    using CoreStep = native_order::Preparation<native_order::Installed>;
    bool settle_step(NativeStrategyHost& engine, const CoreStep& step);
    // One trigger transition that the order machine has found, handed to the
    // request core with the run's activation grid: a level that a turn has met
    // and the current stop-limit activation both take it. `buys`: the side on
    // which the order trades.
    CoreStep trigger_step(const native_order::RequestHandle& target,
                          const native_order::TriggerTransition& transition,
                          std::optional<bool> buys);
    // False if the step stopped the run.
    bool install_turn_step(NativeStrategyHost&, const CoreStep&);
    // What every install does once the core has committed: the committed
    // events noted, the timeline caught up.
    void note_install(const native_order::EventRange& events) noexcept;
    void place_installed(NativeStrategyHost&, const native_order::RequestHandle&, std::uint64_t previous,
                         std::optional<NativeOrderLink::Quote>&& quoted, bool goes_on = false);
    // A trail counts the price of its call in this run. If that price starts it, the journal
    // hears of the start here, at a point of its own.
    void start_trail(NativeStrategyHost&, const native_order::RequestHandle&);
    // The next request gets its number from the queue that it is going to stand in.
    inline void number_next(NativeStrategyHost&);
    // Withdraws the orders that stand beside the requests in the queue, without a test all of
    // them. It answers how many have gone.
    std::size_t withdraw_others(NativeStrategyHost&, const NativeOrderLink::Queue::Wanted&);
    template<class Change>
    inline void queue_installed(NativeStrategyHost&, Change);
    // The journal's side of a new order at market for itself (native_matching::alone_at_market).
    // Answers the number of its event, or 0 if the long way has the call. `steps` is its size in
    // the queue, 0 for a close of everything.
    inline std::uint64_t submit_alone(NativeStrategyHost&, const native_order::Request&,
                                      native_order::CommandSurface, NativeOrderLink::Steps& steps);
    // The journal's side of a replace that only moves a price. Answers the number of its event,
    // or 0 if it is no such call. `row` is where the order stood among the living ones.
    inline std::uint64_t move_request(
        NativeStrategyHost&, const native_order::RequestHandle& target, const native_order::Request&,
        const native_order::ReplaceOptions&, std::pair<int64_t, int>& at, std::size_t& row);
    // What follows a replace that the journal has taken. `place` puts the order into the queue.
    template<class Place>
    void follow_replace(NativeStrategyHost&, const native_order::RequestHandle& target,
                        std::uint64_t ordinal, std::pair<int64_t, int> at, bool kept_handle, Place place);
    native_order::SubmitResult submit_with_surface(
            NativeStrategyHost& engine, const native_order::Request& request,
            native_order::CommandSurface surface);
    native_order::ReplaceResult replace_with_surface(
            NativeStrategyHost& engine, const native_order::RequestHandle& target,
            const native_order::Request& request, native_order::CommandSurface surface,
            const native_order::ReplaceOptions& options = {});
    // `effect` is what the order that traded names for the others of its group.
    void queue_group_member(std::uint64_t incarnation, native_order::GroupEffect effect,
                            order_machine::Group::Cut cut);
    // The machine says that the fill of `source` reaches another order of its group, and what it
    // does to that one. The journal has them both: it ends a request only with its order.
    void reaches_group_member(std::uint64_t source, std::uint64_t incarnation, order_machine::Group::Cut cut);
    // `refused`: the time and the bar of an order that was refused above its highest price. The
    // others of its group end then as at a fill.
    void drain_group(NativeStrategyHost& engine, const native_order::EventId& cause,
                     NativeFailureOperation operation,
                     std::optional<std::pair<int64_t, int>> refused = {});
    // `filler` is the order that traded, at the evaluation's cursor. `row` is the fill's
    // place in the journal.
    void drain_after_applied(NativeStrategyHost& engine, const native_order::EventId& applied,
                             const native_order::RequestHandle& filler, std::size_t row,
                             const native_order::EvaluationContext& evaluation);
    // What the legs on a new lot have from its fill.
    struct Opening {
        explicit Opening(const native_order::ExecutionAppliedEvent& event);
        native_order::EventId fill;
        native_order::MatchCursor cursor;
        std::int64_t cycle, time;
        native_order::Side side;
    };
    // Their rows, in a batch whose first row has this number.
    void arm_legs(native_order::WorkingRequestCore::EventBatch& batch, std::uint64_t first,
                  const Opening& opening, std::size_t count, const ChildOrder& leg_at);
    // Would `fill` end this order as another member of its group? Asked for an order
    // that the fill leaves without its lots or its parent, for the group comes first.
    bool ended_by_group(const native_order::RequestHandle& order,
                        const native_order::ExecutionAppliedEvent& fill) const;
    // `cause` has ended `parent`, or all the orders that the fill at `row` has put into
    // the list. What waits for one of them ends too, at the time and the bar of `cause`.
    void end_children(NativeStrategyHost& engine, const native_order::EventId& cause,
                      std::pair<int64_t, int> at, NativeFailureOperation operation,
                      const native_order::RequestHandle& parent = {},
                      std::optional<std::size_t> row = {});
    // A request's trigger as the prices before the present turn have left it.
    native_order::TriggerState trail_moved(const native_order::LiveRequest& live,
                                           std::size_t likely) const;
    void record_driver(const NativeDriverPoint& point);
    void keep_row(const NativeDriverPoint& point);
    // V19-B: the run's event retention (Window without a spec), and the
    // retirement itself: the acknowledged -- or, for a host that never
    // acknowledged, every -- journal event at or below the ordinal of the
    // oldest applied notification still queued, the kernel's own reader.
    NativeEventRetention retention() const noexcept;
    void retire_journal() noexcept;
    [[gnu::noinline]] void retire_read_journal() noexcept;
    NativeCoordinate coordinate_from(const native_calendar::NativeInterval& interval,
                                     int script_index, int input_index, int64_t effective,
                                     NativePriceProvenance provenance,
                                     NativePathPhase phase) const;
    template<class Tick> bool preflight_ticks(NativeStrategyHost&, const Tick*, int);
    template<class Tick> bool push_tick_batch(NativeStrategyHost&, const Tick*, int);
    bool push_stream_price(NativeStrategyHost&, const TradeTick&, NativePriceProvenance);
    bool deliver_tick(NativeStrategyHost& engine, const TradeTick& tick);
    bool deliver_stream_calculation(NativeStrategyHost&, const TradeTick& quote);
    // The cooperative abort alone: check_abort_or_projection's first half, for
    // a boundary no host code has run since the last full check. Both answer
    // a boundary that passes inline and leave the failure to latch_abort and
    // latch_projection_mismatch (the reused per-pump storage).
    [[gnu::always_inline]]
    bool check_abort(NativeStrategyHost& engine, NativeFailureOperation operation,
                     uint64_t ordinal = 0) {
        if (failed()) return false;
        if (!engine.abort_requested_.load(std::memory_order_relaxed)) return true;
        latch_abort(engine, operation, ordinal);
        return false;
    }
    // The abort, then the projected engine fields against the applied spec
    // (projection_ok). Inside a pump (PumpScope) the second half is deferred to
    // the pump's own boundaries, so a callback or policy-hook boundary checks the
    // abort alone (v19, lane V19-C).
    [[gnu::always_inline]]
    bool check_abort_or_projection(NativeStrategyHost& engine, NativeFailureOperation operation,
                                   uint64_t ordinal = 0) {
        if (!check_abort(engine, operation, ordinal)) return false;
        return projection_deferred_ || check_projection(engine, operation, ordinal);
    }
    // The projection half alone, never deferred: an in-callback execution's own
    // precondition (execute_current).
    bool check_projection(NativeStrategyHost& engine, NativeFailureOperation operation,
                          uint64_t ordinal = 0) {
        if (projection_ok(engine)) return true;
        latch_projection_mismatch(engine, operation, ordinal);
        return false;
    }
    [[gnu::cold]] void latch_abort(NativeStrategyHost& engine, NativeFailureOperation operation,
                                   uint64_t ordinal);
    // SIGTERM is deliberately absent from the mid-bar abort checks above.
    // Called before the first host callback, between completed input bars,
    // or after all supplied inputs and the batch's natural final seal return.
    bool check_sigterm_abort(NativeStrategyHost& engine, bool strategy_started);
    // Behind a SIGTERM that has arrived. True for a run that it doesn't end.
    [[gnu::cold]] bool heed_sigterm(NativeStrategyHost& engine, bool strategy_started);
    [[gnu::cold]] void latch_projection_mismatch(NativeStrategyHost& engine,
                                                 NativeFailureOperation operation, uint64_t ordinal);
    // One pump: a batch's whole input loop, or one public stream input. While
    // one is open, check_abort_or_projection defers its projection compare to
    // the pump's boundaries -- before its first input and after its last -- and
    // a host that writes a projected field inside the pump fails there, with
    // the pump's operation and ordinal 0. The outermost pump's end also hands
    // back the runtime block a call inside it installed (pump_ambient).
    // Derived call-stack state, never folded.
    class PumpScope {
    public:
        explicit PumpScope(NativeExecutionConsumer& consumer) noexcept
            : consumer_(consumer), prior_(consumer.projection_deferred_) {
            consumer_.projection_deferred_ = true;
        }
        ~PumpScope() {
            if (!prior_ && consumer_.ambient_thread_) {
                internal::uninstall_runtime_ambient(consumer_.ambient_,
                                                    consumer_.ambient_covered_);
                consumer_.ambient_thread_ = nullptr;
            }
            consumer_.projection_deferred_ = prior_;
        }
        PumpScope(const PumpScope&) = delete;
        PumpScope& operator=(const PumpScope&) = delete;

    private:
        NativeExecutionConsumer& consumer_;
        bool prior_;
    };
    // One call of the host. Its thread finds this run's bounds of lists and
    // the bar that a full map names. However the call ends, the thread then
    // has again what it had before.
    class HostCallScope {
    public:
        HostCallScope(NativeExecutionConsumer& consumer, const int* native_bar) noexcept
            : consumer_(consumer),
              block_(consumer.ambient_thread_ ? nullptr : &internal::runtime_ambient()) {
            auto& ambient = in_force();
            limits_ = ambient.exchange_limits(consumer.list_limits_.get());
            map_bar_ = ambient.map_bar;
            ambient.map_bar = {native_bar, false};
        }
        ~HostCallScope() {
            auto& ambient = in_force();
            ambient.run_limits = limits_;
            ambient.map_bar = map_bar_;
        }
        HostCallScope(const HostCallScope&) = delete;
        HostCallScope& operator=(const HostCallScope&) = delete;

    private:
        // The call itself can put the pump's block in force (pump_ambient).
        internal::RuntimeAmbient& in_force() const noexcept {
            return consumer_.ambient_thread_ ? *consumer_.ambient_thread_->installed : *block_;
        }

        NativeExecutionConsumer& consumer_;
        internal::RuntimeAmbient* block_;
        const detail::ListLimits* limits_;
        detail::MapBarContext map_bar_;
    };
    bool projection_deferred_ = false;
    [[gnu::cold]] void present_refusal(NativeStrategyHost& engine, const char* text,
                                       RunFailureCode code = RunFailureCode::engine_invariant,
                                       const RunFailureArgs& args = {});
    // Ends the inputs that are over at `through_ms`: a time that was told, or the open of the input
    // that a `trade` begins.
    bool finalize_elapsed_input(NativeStrategyHost& engine, int64_t through_ms, bool trade = false);
    bool deliver_quiet_input(NativeStrategyHost& engine,
                             const native_calendar::NativeInterval& interval,
                             std::optional<int64_t> next);
    // Calculates the chart's bar once its trading is over at `told`, whether a bar, a time or
    // the end of the run tells it (`ends_run`: nothing comes behind it).
    bool end_traded_bar(NativeStrategyHost& engine, int64_t told, NativeCompletionKind kind,
                        bool ends_run = false);
    // Whether the feed has promised a closing print that the chart's bar opened at `bar_open`
    // still lacks: its inputs reach until `end`, the close itself. It promises those at the last
    // close of a trading day, and with prints_at_breaks also in front of each break inside the day.
    bool print_due(const NativeStrategyHost& engine, int64_t bar_open, int64_t end) const;
    bool finalize_observed_tick_slot(NativeStrategyHost& engine,
                                     const native_calendar::NativeInterval& interval,
                                     NativeCompletionKind kind,
                                     std::optional<int64_t> next = std::nullopt);
    void note_committed_events(const native_order::EventRange& events) noexcept;
    void note_numbers() noexcept; // the same for a step that leaves no receipt
    void note_cohort_receipts() noexcept;
    // Advance only final rows. Debug notification checks need no digest
    // answer over the suffix whose applied callbacks have not returned.
    void advance_closed_rows_prefix(const TradeLedger& rows) const;
    void verify_closed_rows(const NativeStrategyHost& engine) const;
    void rewind_closed_rows(std::size_t first) const;
    void write_streamed_trade(const NativeStrategyHost& engine, std::size_t global, const TradeC& row) const;
    void fill_streamed_report(const NativeStrategyHost& engine, ReportC* out) const;
    uint64_t spec_digest(const NativeRunSpec& spec, uint64_t run_base) const noexcept;
    std::optional<std::uint64_t> past_listed_days(const NativeRunSpec& spec) const;
    template <class Of> Of numbered(Of of) const noexcept;
    void forget_spec_digests() const noexcept;

    NativeLifecycle state_{NativeUnconfigured{}};
    // One native callback target, borrowed for the lifetime of this run.
    NativeStrategyHost* downcast_host_ = nullptr;
    // The running spec and the label policy the per-bar interval lookups
    // read, taken once per begin_ready (cache_running_policy). Non-null
    // exactly while state_ holds NativeRunning: that alternative's spec lives
    // in place in state_, no in-run path writes the fields the policy is
    // derived from (the begin-time declarations rewrite `subscriptions` and
    // `auxiliary_feed` alone, and pairing_ is only written before Running),
    // and every other write of state_ is preceded by leave_running(). While
    // it is null, spec_ptr() and the three predicates probe as they always
    // did. Derived, never folded.
    const NativeRunSpec* running_spec_ = nullptr;
    bool running_undetected_ = false;
    bool running_tolerant_labels_ = false;
    bool running_raw_labels_ = false;
    void cache_running_policy() noexcept;
    // What a fill has to ask of this run beside its own order, taken with the running spec: a
    // bit for each hook that the host has (bit_of), and these. The run's settings stand still.
    // The host can still say that it has a hook or has none.
    enum FillAsks : std::uint32_t {
        OwnsExcursions = 1U << 16,
        KeepsAccount = 1U << 17, // a row of the account for each fill
        HasLimits = 1U << 18,
        LooksReported = 1U << 19,
        CalculatesOnFills = 1U << 20,
        HasTolerance = 1U << 21 // NativeRunSpec::quantity_tolerance
    };
    std::uint32_t fill_asks_ = 0;
    std::uint32_t asks_of_fills() const noexcept;
    // Does anybody wait for the notice of a fill?
    bool hears_fills() const noexcept {
        return fill_asks_ & (HasLimits | CalculatesOnFills | bit_of(HostHook::Applied));
    }
    // Physical settings only. Each attempt snapshots before any host provider
    // can construct a run store; an idle replacement leaves that copy intact.
    // Layout 27 reserved three copies of the policy through ledger_cache_max_bytes.
    // Keep the hot settings inline. The temporary admission image and the
    // source link settings have stable owners outside the live reader's layout.
    struct AdmissionPolicies {
        CacheDefaults cache;
        TradeCachePolicy trade;
        CacheDefaults::LinkWindows link;
        std::size_t row_store_bytes = std::numeric_limits<std::size_t>::max();
        internal::RowStores rows;
    };
    CacheDefaults cache_policy_config_{}, cache_policy_run_{};
    TradeCachePolicy trade_cache_config_{}, trade_cache_run_{};
    std::unique_ptr<AdmissionPolicies> attempt_ = std::make_unique<AdmissionPolicies>();
    std::unique_ptr<detail::PendingWindows> link_config_ = std::make_unique<detail::PendingWindows>();
    std::unique_ptr<CacheDefaults::LinkWindows> link_run_ = std::make_unique<CacheDefaults::LinkWindows>();
    static_assert(2 * (sizeof(CacheDefaults) + sizeof(TradeCachePolicy))
                  + sizeof(attempt_) + sizeof(link_config_) + sizeof(link_run_)
                  == 3 * offsetof(CacheDefaults, order_cache_bytes));
    ScratchIoPolicy scratch_io_policy_config_{};
    ScratchIoPolicy scratch_io_policy_attempt_{};
    ScratchIoPolicy scratch_io_policy_run_{};
    bool cache_policy_preparing_ = false;
    void leave_running() noexcept;
    // The caches beside the lookups they replace, compared bit for bit by
    // tests/test_native_callback_caches.cpp.
    friend struct NativeExecutionConsumerProbe;
    uint64_t consumed_high_water_ = 0;
    // The attempt ledger, report presentation only, never a run input, hashed
    // or reset by a run. rows_current_: the retained rows belong to the latest
    // attempt that could own them (set by begin_ready after the reset, cleared
    // by a call entered while nothing is live). batch_current_: the latest
    // call began (what fill_report gates on; cleared by a call over a live
    // attempt, restored by the outermost call's exit). in_attempt_call_: open.
    bool rows_current_ = true;
    bool batch_current_ = true;
    bool in_attempt_call_ = false;
    std::string bound_session_key_;
    native_order::WorkingRequestCore requests_{{"unbound", 1}};
    uint64_t next_timeline_ordinal_ = 1;
    int64_t decision_floor_ms_ = 0;
    bool has_floor_ = false;
    native_calendar::SessionCalendar calendar_{};
    native_calendar::Timeframe input_tf_{};
    native_calendar::Timeframe script_tf_{};
    std::optional<native_calendar::Timeframe> intrabar_tf_;
    native_calendar::TimeframeCompatibility pairing_{};
    // Representation-only bindings: continuation identity folds their logical
    // content through bound_bar_components_, never pointer addresses or tags.
    struct BarViewBinding {
        detail::ScratchArray<std::optional<NativeInstrumentFeedView>> descriptors;
        detail::ScratchArray<const NativeInstrumentFeedView*> slots;
        DayLabels chart_labels;
        const SessionDates* trading_days = nullptr;  // the host's list of all of them, or null
        bool days_across_bars = false;  // and whether one of them begins in the bar before its own
        // Ordered chart bars with no contributing input. Derived from the
        // host's recorded series; they never enter the lower feed.
        std::vector<Bar> chart_only;
        std::unique_ptr<NativeLowerPathSource> lower_path;
        NativeBarView lower_segment{nullptr, 0};
        std::size_t lower_count = 0; // represented by the lower component digest
        NativeBarViews context() const noexcept {
            return {slots.empty() ? nullptr : slots.data(), slots.size(),
                    lower_path.get(), lower_segment};
        }
        bool borrowed() const noexcept {
            if (lower_path) return true;
            for (const auto* slot : slots) if (slot != nullptr) return true;
            return false;
        }
    };
    BarViewBinding pending_bar_views_;
    BarViewBinding active_bar_views_;
    std::optional<SpecBarDigests> bound_bar_components_;
    bool detached_bar_views_ = false;
    void detach_bar_views() noexcept;
    std::optional<NativeFxCurve> staged_fx_curve_;
    bool staged_ingress_fx_ = false;
    bool in_callback_ = false;
    CallbackPhase callback_phase_ = CallbackPhase::None;
    bool preparing_begin_ = false;
    mutable bool consuming_request_ = false;
    bool draining_notifications_ = false;
    mutable Watch watch_ = Watch::None;
    Walk walk_ = Walk::Whole;
    FrameSlot current_frame_;
    const NativeCurrentPointView* published_point_ = nullptr; // borrowed during CalculationScope
    // The price at which the program hears of the fills of a step, for as long as it does (BarPath).
    const NativeDriverPoint* heard_at_ = nullptr;
    std::vector<AppliedNotification> applied_notifications_;
    std::size_t notification_head_ = 0;
    // The last fill of this price has waited for nobody. It stands in `passed_fill_` alone, for
    // the end of the price.
    bool fill_passed_ = false;
    bool processing_input_ = false;
    InputMode input_mode_ = InputMode::Unselected;
    // The caller's last word was a time, and no input has come since.
    bool time_said_ = false;
    // How late it is, where that is earlier than the decision floor: an input or a chart bar that
    // the close cuts short counts until its nominal end, as in a batch, and the floor lies there.
    std::optional<int64_t> told_ms_;
    int next_interval_index_ = 0;
    int next_script_index_ = 0;
    std::optional<int64_t> current_input_open_;
    std::optional<native_calendar::NativeInterval> last_accepted_input_;
    uint64_t last_tick_sequence_ = 0;
    bool has_tick_sequence_ = false;
    // Can an open lot hold more or less than its count, or end between two declared steps?
    // The fill that leaves such a lot says so, until nothing is held.
    bool uneven_lots_ = false;
    ScriptBucket script_{};
    // Declared higher-timeframe series: empty for every spec that declares
    // none, which is the whole source-projected population.
    std::vector<TimeframeSubscription> subscriptions_{};
    // Borrowed during subscription setup and pumping; cleared at each exit.
    // Transport, never continuation state. Live inputs have no successor.
    const Bar* subscription_input_bars_ = nullptr;
    int subscription_input_n_ = 0;
    std::optional<std::int64_t> subscription_next_input_ms(int index) const noexcept;

    // How many of the inputs the declared series were resolved over at begin
    // are warmup, i.e. where a stream's historical phase ends and its live
    // phase starts. -1 for a batch run, whose every input is historical.
    int subscription_warmup_inputs_ = -1;
    // Where this consumer's own evaluator states start in
    // NativeStrategyHost::security_eval_states_. Zero for every host that
    // registers none of its own, which is the whole established population.
    std::size_t subscription_states_base_ = 0;
    // The declared auxiliary feed's parsed timeframe, and the bars a realtime
    // stream appended to it with their running content digest. All three are
    // empty for every run that declares no feed.
    std::optional<native_calendar::Timeframe> auxiliary_tf_{};
    std::vector<Bar> auxiliary_appended_{};
    std::uint64_t auxiliary_appended_digest_ = 0;
    // True only inside the kernel's own registration of the declared series,
    // which runs after the run is Running and calls no host callback.
    bool wiring_subscriptions_ = false;
    // True only inside on_native_run_begin, where
    // declare_timeframe_subscriptions() is legal.
    bool in_run_begin_ = false;
    // Borrowed begin arguments, valid only inside one public begin call.
    const Bar* begin_bars_ = nullptr;
    int begin_n_ = 0;
    bool begin_is_stream_ = false, run_is_stream_ = false;  // run_is_stream_ lasts the whole run
    // From date_rows: the timeframe of the rows that it reads, where they are stamped, as at the close of their
    // own day (internal::row_stamps), whether that is open, and these rows where a stamp has moved. Then the early
    // closes that the stamps show, each with the usual one of its day (untold_close).
    CalendarPeriod dated_unit_ = CalendarPeriod::NONE;
    std::optional<internal::RowStamps> row_stamps_;
    enum class InQuestion : unsigned char { nothing, at_closes, behind_closes };
    InQuestion closes_in_question_ = InQuestion::nothing;
    std::vector<Bar> dated_rows_;
    std::vector<std::pair<std::int64_t, std::int64_t>> untold_closes_;
    // The timeframe of rows that are chart bars themselves, with the provider's list of all trading days, and the
    // answers of rows_for_requests: the stamps that `count` rows from `from` on had, and these rows with their new
    // ones. Both are empty where no stamp has moved. An answer stays where it is until the next begin, since a batch
    // lends it to the requests that are made during the run. The rows at `from` can be gone by then. In a run that
    // joins its chart from such rows and has moved some, the only answer says from which ones it has made them.
    // Without that list the finer bars beside a file of last closes show its days, or the file itself (shown_days_).
    // Weeks and months can carry dates alone (own_dates_, internal::stamps_are_dates). The history of a live run says
    // it for all of its rows.
    // `own_count_` is how many days, weeks or months each of the rows has where other bars lie beside them, else one.
    // `own_begin_` is where the exchange's first day opens beside weeks or months at their closes (date_rows).
    CalendarPeriod own_unit_ = CalendarPeriod::NONE;
    bool own_dates_ = false;
    int own_count_ = 1;
    const SessionDates* own_days_ = nullptr;
    std::optional<std::int64_t> own_begin_;
    SessionDates shown_days_;
    struct RequestRows {
        const Bar* from;
        std::size_t count;
        std::int64_t last;  // the stamp of the last one
        std::vector<Bar> rows;
        std::vector<std::int64_t> stamps;
    };
    mutable std::deque<RequestRows> request_rows_;
    // And the rows that the hours hold, where others are left out, or have joined the row before them.
    detail::ScratchArray<Bar> kept_rows_;
    // Reads `count` rows from now on, which `write` puts into a list of the run's own.
    template<class Write> void read_own_rows(std::size_t count, Write write);
    void join_rows_behind_close(const SymInfo&, const native_calendar::Timeframe* input);
    void keep_rows_in_hours(const SymInfo&, const SessionDates& trading_days,
                            const native_calendar::SessionCalendar& hours, std::int64_t seconds,
                            bool closing_prints);
    void count_left_out(NativeStrategyHost&, const NativeBeginArgs& given) noexcept;
    bool beside_hours(const NativeStrategyHost&, const native_calendar::NativeInterval& slot, std::int64_t at);
    void note_inside(std::int64_t at);
    bool in_evening_off(const SymInfo&, std::int64_t at) const;
    bool hours_alone_ = false;  // the chart holds the trading in the hours alone
    // The newest date on which a live run has traded inside them, at first that of the last row of its
    // history: when the hours open there, in minutes since 1970. A later date has not traded in its hours yet.
    std::int32_t inside_day_ = std::numeric_limits<std::int32_t>::min();
    std::optional<std::int64_t> inside_ms() const noexcept {
        if (inside_day_ == std::numeric_limits<std::int32_t>::min()) return std::nullopt;
        return inside_day_ * std::int64_t{60'000};
    }
    // Up to here every later trade lies inside them, as the last question about one has said.
    std::int64_t inside_until_ = std::numeric_limits<std::int64_t>::min();
    std::size_t left_out_ = 0;
    // The whole history of a run that is loaded, while its start has one row of it.
    const Bar* load_bars_ = nullptr;
    int load_n_ = 0;
    // The input array pump_batch is consuming, borrowed for that call alone:
    // the bars a script bar's session-day facts read before and after it
    // (present_session_day). Input, not state, like the subscription view.
    const Bar* pump_bars_ = nullptr;
    int pump_n_ = 0;
    // The last script bar read off the pumped array, or sealed by a stream: its
    // final input's index and its label, which is the next bar's "before".
    mutable int pumped_last_index_ = -1;
    mutable int64_t pumped_last_label_ = 0;
    // The session day the facts were last read on: a memo over the run's
    // calendar, rebuilt whenever calendar_ is, so one session day is resolved
    // once rather than once per bar. Derived, never folded.
    mutable std::optional<native_calendar::NativeSessionDay> session_day_memo_;
    // Every session day read off calendar_, for every interval and in-session
    // lookup the consumer makes (native_calendar_memo.hpp): the few days a
    // run's bars fall in are resolved once, not once per lookup. A memo over
    // calendar_ and the run's dates with hours of their own, rebuilt whenever
    // calendar_ is. Derived, never folded.
    mutable native_calendar::SessionDayMemo calendar_memo_;
    // The last two session points answered (session_point). Derived, never
    // folded; a point whose resolution threw is never held.
    mutable std::array<SessionPointMemo, 2> session_points_{};
    mutable std::size_t session_point_next_ = 0;
    // The last few entries certify_cycle made, certified or not (a bar asks
    // for its own day and its neighbours'), and the one asked last. Derived,
    // never folded.
    mutable std::array<CertifiedCycle, 4> certified_cycles_{};
    mutable std::size_t certified_cycle_next_ = 0;
    mutable std::size_t certified_cycle_last_ = 0;
    // Forget every memo over the calendar and the lookups it keys: called
    // wherever calendar_ is rebuilt, with the hours that single dates have of
    // their own in the run that begins. Hours of several entries have their days
    // from its list of all trading days as well (SessionDayMemo::own_hours).
    void reset_calendar_memos(const SessionCorrections& own_hours, const SessionDates* trading_days = nullptr) const {
        session_day_memo_.reset();
        calendar_memo_.reset();
        calendar_memo_.own_hours(calendar_, own_hours, false, trading_days);
        session_points_ = {};
        session_point_next_ = 0;
        for (CertifiedCycle& cycle : certified_cycles_) cycle.origin_ms = cycle.next_origin_ms = 0;
        certified_cycle_next_ = 0;
        certified_cycle_last_ = 0;
        clock_.clear();
    }
    struct TickVolume {
        int64_t units = 0;
        double sum = 0.0;
        double compensation = 0.0;
        double divisor = 1.0;
        int decimal_places = 0;
        bool exact = false;

        void reset(const std::optional<double>& step) noexcept;
        void add(double quantity) noexcept;
        double value() const noexcept;
        double decimal_value(int64_t quantity_units) const noexcept;
    };
    TickVolume forming_tick_volume_{};
    TickVolume partial_tick_volume_{};
    Bar forming_{};
    bool has_forming_ = false;
    double last_price_ = 0.0;
    bool has_last_price_ = false;
    int64_t last_print_time_ms_ = 0;
    // What the host says, from the end of the warmup on (NativeStrategyHost::native_stream_marks).
    NativeStreamMarks stream_marks_ = NativeStreamMarks::Ignored;
    bool has_stream_marks_ = false;
    // Taken from the run spec before the first input. A report read after the
    // run still asks for them.
    bool report_every_look_ = false;
    bool report_entry_fee_when_paid_ = false;
    // What counts for the largest position. True: the size held after every
    // fill. False, for a host that marks its report itself and did not ask for
    // every look: the size held at its marks, and nothing between them.
    bool fills_raise_position_peaks_ = true;
    std::vector<NativeDriverPoint> driver_log_;
    std::vector<NativeAccountObservation> account_log_;
    // V19-B: the newest driver point and account observation the run
    // produced, retained or not -- the stream's high water, which
    // event_high_water() answers under every retention. Readback state only.
    uint64_t last_driver_ordinal_ = 0;
    uint64_t last_account_ordinal_ = 0;
    // How many points of its path the run has walked, up to two.
    std::size_t driver_mark_count_ = 0;
    // The context the program gets. It is the frame's own, held or not.
    NativeDecisionContext& callback_context_ = current_frame_.context();
    // Borrowed while the input is consumed; stamp and interval are copies no callback can edit.
    struct AcceptedInput {
        const NativeInputContext& context;
        const Bar& bar;
        std::int64_t stamp;
        const native_calendar::NativeInterval& interval;
    };
    const AcceptedInput* accepted_input_ = nullptr;
    std::optional<NativeInputContext> input_callback_context_;
    std::optional<Bar> input_callback_bar_;
    std::optional<NativeTickContext> tick_callback_context_;
    std::optional<Bar> tick_callback_bar_;
    NativeDriverStatistics driver_statistics_{};
    std::optional<native_calendar::TimezoneIdentityDescriptor> tz_identity_{};
    // V19-B: whether the host acknowledged at least once this run, and the
    // newest ordinal it acknowledged. Reader bookkeeping for the journal
    // window -- it decides which retained events a later boundary retires and
    // nothing else -- so it is folded into nothing. Reset at begin.
    bool events_acknowledged_ = false;
    uint64_t acknowledged_through_ = 0;
    // What the window let go unread, per kind (events_dropped). Reader
    // bookkeeping like the acknowledgement above: folded into nothing.
    uint64_t dropped_commands_ = 0;
    uint64_t dropped_drivers_ = 0;
    uint64_t dropped_accounts_ = 0;
    std::unique_ptr<NativeOrderLink> orders_;
    // The all-day calendar a CalendarDayInTimezone basis keys on. It is derived
    // from the already hashed spec and folds nothing, exactly as `calendar_` does.
    std::optional<native_calendar::SessionCalendar> risk_day_calendar_;
    // Cleared at staged ingress.
    mutable RunClock clock_{};
    static_assert(sizeof(RunClock) == 248);
    // The host excursion and bracket-cause integration: the spec's bar-array digests, taken once per staged spec.
    // A pure cache of values the continuation already folds -- configure and
    // the two run-begin declarations that rewrite an array clear it -- so a
    // continuation read at every report point is not linear in the feed.
    mutable std::optional<SpecBarDigests> spec_bar_digests_;
    const SpecBarDigests& spec_bar_digests(const NativeRunSpec& spec) const noexcept;
    // The spec as the continuation folds it, one word taken once per
    // applied spec and run generation (spec_digest). The same pure cache
    // discipline as spec_bar_digests_, cleared with it (forget_spec_digests).
    mutable std::optional<uint64_t> spec_digest_;
    mutable uint64_t spec_digest_run_base_ = 0;
    // Running digests of the order core's append-only rows, folded once
    // each at the commit that adds the row (note_committed_events,
    // note_cohort_receipts) and folded into the continuation as (count, h):
    // the group-effect receipts and the cohort receipts. The journal keeps
    // those of its events itself. Reset with the request core in begin_ready.
    AppendDigest group_receipts_{};
    AppendDigest cohort_receipts_{};
    // Closed rows: the running digest over
    // trades_[0, closed_rows_digested_), and the mark below which rows are
    // final -- every row an execution booked whose applied notification has
    // returned. Derived from the engine's rows; reset with them in begin_ready.
    mutable std::uint64_t closed_rows_digest_ = 1469598103934665603ULL;
    mutable std::size_t closed_rows_digested_ = 0;
    std::size_t closed_rows_final_ = 0;
    // Only the newest checkpoints stay resident. An older amendment restarts
    // at the sealed seed and replays exact rows from the external ledger.
    static constexpr std::size_t kClosedRowCheckpoints = 64;
    mutable std::vector<std::uint64_t> closed_row_prefix_ = [] {
        std::vector<std::uint64_t> values;
        values.reserve(kClosedRowCheckpoints);
        return values;
    }();
    ClosedTradePrefix closed_trade_prefix_;
    std::int64_t closed_trade_seal_bar_ = std::numeric_limits<std::int64_t>::min();
    // The size of the ledger when every row that may go had been found.
    mutable std::size_t closed_rows_searched_ = 0;
    // Report output only: neither this fold nor ClosedTradeReport participates
    // in StateFold, closed_rows_digest or the source host extension hash.
    // Persistent state advances at seal only; finalization folds a COPY.
    struct ReportTradeSummary {
        pf_report_sink_summary_v1 value{};
        double cumulative = 0.0;
        double peak = 0.0;
        bool has_trade = false;
        void fold(const TradeC& row, bool counted = true) noexcept;
    };
    struct ClosedTradeReport {
        ClosedTradeReport(double capital, order_action::Arithmetic how)
            : all(metrics::TradeFilter::ALL, capital, how),
              longs(metrics::TradeFilter::LONG, capital, how),
              shorts(metrics::TradeFilter::SHORT, capital, how) {}
        metrics::TradeStatsAccumulator all, longs, shorts;
        ReportTradeSummary summary;
        // Selected carry-in validation must still inspect sealed entry times.
        std::int64_t first_entry_time = std::numeric_limits<std::int64_t>::max();
    };
    std::unique_ptr<ClosedTradeReport> closed_trade_report_;
    // A host-owned margin verdict is part of the continuation only when the
    // generic spec actually exposes an initial-margin gate.  Source specs do
    // not set that gate, preserving their established fingerprint while the
    // new generic authority remains hash-visible for native hosts.
    mutable AppendDigest precommit_digest_{};
    // L5 calculation timing. All of this is derived observation over the
    // already hashed driver/notification state: the partial bar is the fold
    // of points the driver log already holds, the epoch is a cursor counter,
    // and the two totals are readbacks. They fold into the continuation
    // digest only for a spec that actually opted into a non-default cadence,
    // so a default spec keeps the continuation identity it had before this
    // lane (the precommit_digest_ precedent).
    Bar partial_{};
    bool partial_has_ = false;
    // The bar a mid-path callback is calculating: the script bar under
    // delivery in batch, the print's value bar in a stream. Borrowed nowhere:
    // it is an owning copy taken when delivery begins.
    Bar calculating_bar_{};
    bool calculating_bar_has_ = false;
    // Nothing waited at the opening of the last bar, and the clock held it (passes_opening).
    bool passed_plain_ = false;
    int64_t partial_script_open_ms_ = 0;
    uint64_t point_epoch_ = 0;
    uint64_t recalc_epoch_ = 0;
    uint32_t recalc_epoch_count_ = 0;
    uint64_t recalculations_ = 0;
    uint64_t recalculations_skipped_ = 0;
    // Sample workspace cleared at each script bar, never read across bars.
    std::vector<double> intrabar_samples_;
    // set_point_guards: a choice between two computations of the same values,
    // not run state.
    bool point_guards_ = true;
    // The host's parked lookup cache (adopt_host_cache) and its switch.
    // Never read by the consumer, dropped at every run begin.
    std::unique_ptr<NativeHostCache> host_cache_;
    bool host_cache_enabled_ = true;
    // set_retire_every_point's switch; kRetireEveryPointDefault above.
    bool retire_every_point_ = kRetireEveryPointDefault;
    // set_retention_override's choice, when a test made one.
    std::optional<NativeEventRetention> retention_override_;
    // Each gap finishes one range. Its endpoints fold once at installation;
    // the open range stays separate because later handles can extend it.
    // Reset with the other digests.
    AppendDigest issued_ranges_{};
    // consume_matched_request's precommit view, written whole for each fill
    // and shown to the host only inside that fill's precommit call (which
    // cannot start another fill), so its closed-row vector keeps capacity
    // instead of being allocated at every closing fill.
    NativePrecommitView precommit_view_;
    // set_quiet_point_match's switch, a choice between two computations of
    // the same values, and the points the short-cut matched this run (reset
    // at every begin): a witness's probe, never read by the run, folded into
    // nothing.
    bool quiet_point_match_ = true;
    uint64_t quiet_points_ = 0;
    // The hooks the host declared it implements (declare_hook), one bit each:
    // all, until it declares otherwise. Beside them those of which its class has
    // a version of its own (note_hooks), 0 until a run has looked at them.
    static constexpr unsigned kLookedAt = 1U << 15;
    static_assert(static_cast<unsigned>(HostHook::Halt) < 15);
    std::uint16_t declared_hooks_ = 0xFFFF, own_hooks_ = 0;
    static bool has_own(const NativeStrategyHost& host, HostHook hook) noexcept;
    bool hears(HostHook hook) const noexcept {
        return declares(hook) && (!own_hooks_ || (own_hooks_ >> static_cast<unsigned>(hook) & 1U) != 0);
    }
    // pump_ambient's block, the block it covers and the thread it is on while
    // it is installed, and the switch and count (the per-pump state cache).
    // Library state held for one pump, never run state, folded into nothing.
    internal::RuntimeAmbient ambient_{};
    internal::RuntimeAmbient* ambient_covered_ = nullptr;
    internal::ThreadRuntimeAmbient* ambient_thread_ = nullptr;
    bool runtime_ambient_enabled_ = true;
    uint64_t ambient_installs_ = 0;
    // The settlement carry's switch and count (set_settlement_carry), and its
    // generation stamp: the fills this consumer has settled, advanced at each
    // settlement, so a stage carried across a precommit call settles only
    // when no fill settled inside the call. Library state, never run state,
    // folded into nothing.
    bool settlement_carry_ = true;
    uint64_t carried_settlements_ = 0;
    uint64_t settlement_generation_ = 0;

public:
    // The selected-window query fence (pineforge/query_refusal.hpp): whether
    // `engine` must refuse broker_state_hash(), stream_state_hash() and the two
    // C exports that wrap them. It reads the engine's execution slot and, for a
    // slot with selected provenance (`native` false), the open flag below --
    // nothing else: no bound(), no execution_consumer() (which would create a
    // consumer), no virtual, no hook, no allocation. `native` true is no
    // selected-run provenance and is never closed. A selected engine is closed
    // unless its current consumer holds positive open evidence, so a copy, which
    // loses the consumer, reads closed and never reopens as OFF. Query and
    // report-control eligibility only; no hash folds it.
    static bool selected_query_closed(const NativeStrategyHost& engine) noexcept;

    // The reentry barrier of a report read, asked by NativeStrategyHost::fill_report
    // BEFORE its rows_are_current gate. A report read from inside a capture or
    // an observer call (the epoch's `dispatching` is held) is refused: the
    // helper latches dispatch_reentry_refused, writes the empty report whole and
    // answers true, so no present_report recurses and the first cause stands. It
    // answers false for every other read, including every OFF engine and a
    // copied value. It reads the slot's pointer in place, allocates nothing and
    // never creates a consumer. The observation getter is not a report read and
    // stays allowed inside the dispatch.
    static bool refuse_report_in_dispatch(const NativeStrategyHost& engine,
                                          ReportC* out) noexcept;

    // The report router, asked by NativeStrategyHost::fill_report right after its
    // rows_are_current gate. A streamable sink uses its prefix/resident-tail
    // path even before a capture seals. Other reads return false for an OFF
    // engine, an admitted-open selected run, or a generation without a window
    // or observer. Remaining reads return true for a closed generation -- a
    // selected window that has sealed, or a generation admitted with an observer
    // (a window or not) that has sealed -- with `*out` written whole: the empty
    // report (every array NULL, every count zero, never freed) unless the
    // engine's own bound consumer holds a captured presentation whose results are
    // open, which a failed, aborted or observer-faulted generation never does, so
    // no present_report runs after any boundary. A local report receives the
    // capture's values; its output-only suffix runs (metrics, diagnostics,
    // trace and recorded hashes) without dispatching any host callback. A sink
    // uses scratch equity. The finished report is published by one assignment,
    // so a throw frees the local and leaves `*out` alone. Repeated reads reuse
    // the capture. The slot is read in place and no consumer is created; a
    // copied value, which lost its consumer, reads empty. All array storage
    // returned without a sink remains independently owned by the caller.
    static bool fill_selected_report(const NativeStrategyHost& engine, ReportC* out);
    // Borrow the captured open-lot view for T emission. Closed rows stay in
    // the ledger; the returned storage is never attached to a caller's report.
    static bool report_sink_open_trades(const NativeStrategyHost& engine,
                                        const TradeC*& rows, int& count) noexcept;
    // Final completed-bar boundary, before a success trailer commits the sink.
    // True means the invocation was aborted and the writer was abandoned.
    static bool abort_before_sink_trailer(NativeStrategyHost& engine);

    // The private bridges behind the four C accessors of
    // pineforge/execution_observer.h and pineforge/selected_window.h. The free
    // functions native_set_execution_observer_v1, native_execution_observation_v1,
    // native_set_selected_window_v1 and native_selected_window_counts_v1 of this
    // epoch delegate here, so the C shims neither allocate nor catch. Each one
    // validates its raw pointers, struct_size and version before it reads
    // another field or changes anything, and answers -1 for a failure of that
    // kind: a null engine or output, a wrong size or version, a null
    // before_results, or window bounds outside T < E within +-(2^53 - 1).
    //
    // A getter reads the engine's execution slot in place: it creates no
    // consumer, calls no host code, builds its answer in a local and writes the
    // caller's output once, whole, on success; a refusal leaves that output
    // alone. execution_observation_v1 answers a fresh snapshot (struct_size and
    // version set, everything else zero) when no consumer is bound, and is
    // allowed inside a dispatch. selected_window_counts_v1 answers 0 only while
    // the latest attempt owns successful selected results, and -2 otherwise,
    // with no consumer bound included.
    //
    // A setter answers -2 for an execution contract other than the 2 that
    // NativeStrategyHost::execution_contract() reports (and, for a non-null observer
    // only, while the v1 report mode or the pending legacy equity mode is
    // SUMMARY_ONLY; that check precedes the -3 answer), -3 for a consumer that is
    // busy (selected_epoch_busy) and -4 when a descriptor needs a consumer and
    // none can be allocated. It copies or clears only its pending descriptor and
    // registration flag (never phase_observed or admitted_selected), and a
    // refusal changes nothing: the first cause, the run failure record and the
    // slot's provenance included. A null descriptor with no consumer bound is
    // accepted without allocating one. No exception leaves any of them.
    static int set_execution_observer_v1(NativeStrategyHost* engine,
                                         const pf_execution_observer_v1* observer) noexcept;
    static int execution_observation_v1(const NativeStrategyHost* engine,
                                        pf_execution_observation_v1* out) noexcept;
    static int set_selected_window_v1(NativeStrategyHost* engine,
                                      const pf_selected_window_config_v1* config) noexcept;
    static int selected_window_counts_v1(const NativeStrategyHost* engine,
                                         pf_selected_window_counts_v1* out) noexcept;

    // The source adapter's read of the selected window, never a C export: the
    // pending configuration (what the next admitted generation will take, read
    // at prepare_native_begin) and the admitted one (what the running generation
    // took, read inside the adapter's callbacks). Each reads the slot's pointer
    // in place and copies the configuration to *out only when it exists,
    // answering true; a null `out`, no consumer or an unset configuration
    // answers false and leaves *out alone. No allocation, callback, mint,
    // validation or mutation, and a true answer does not make a run admitted.
    static bool selected_window_pending(const NativeStrategyHost& engine,
                                        pf_selected_window_config_v1* out) noexcept;
    static bool observer_registered(const NativeStrategyHost& engine) noexcept;
    // Here in the class because every bar of a script asks it, and few runs have
    // a window.
    static bool selected_window_admitted(const NativeStrategyHost& engine,
                                         pf_selected_window_config_v1* out) noexcept {
        const auto* consumer =
            static_cast<const NativeExecutionConsumer*>(engine.execution_consumer_slot_.ptr.get());
        if (out == nullptr || consumer == nullptr || !consumer->selected_epoch_.admitted_selected)
            return false;
        *out = consumer->selected_epoch_.admitted_window;
        return true;
    }

    // Pending or admitted selected/observer capture needs a sink for non-FULL
    // reports until an exact omitted-sequence adapter exists. Reads only.
    static bool report_capture_needs_sink(const NativeStrategyHost& engine,
                                          bool include_pending = true) noexcept;

    // Frees the presentation capture (drop_presentation).
    ~NativeExecutionConsumer() override;

private:
    // The lifecycle primitives, called only on `engine`'s own bound consumer.
    // begin_admitted runs once admission has accepted the run and before its
    // first execution hook, writes the slot's provenance (`native` is
    // !selected) and this consumer's open flag together, and is never reached
    // by a refused begin or configure. seal runs when the run ends Completed,
    // Failed or Aborted: it clears the flag and leaves provenance alone, so a
    // selected engine reads closed from then on.
    void selected_query_begin_admitted(NativeStrategyHost& engine, bool selected) noexcept;
    void selected_query_seal() noexcept;
    // Positive evidence that this consumer's selected run is open. Never
    // hashed, never a broker or trading-state input. Declared last so no member
    // the consumer reads at every point changes offset.
    bool selected_open_ = false;
    // The presentation capture of a selected run. A selected success tail calls
    // capture_presentation once, before the seal: it builds a local report with
    // the trades, the nine diagnostic scalars and the independent equity view --
    // NativeStrategyHost::present_report takes, in the order fill_report gives it --
    // calls that virtual exactly once, frees the local if anything throws, and
    // moves it into presentation_ only on success (replacing, and so freeing, any
    // earlier capture), together with the equity length it took before that call
    // (presentation_metric_equity_len_). Nothing after present_report is
    // captured: the metrics, security diagnostics, trace and recorded hashes are
    // output-only and run after the seal, in fill_selected_report. The terminal
    // helper (terminal_success) is its one caller, under the epoch's dispatch
    // barrier.
    //
    // For a selected generation the equity view is the window's own curve, built
    // here before the one presentation hook: the engine's recorded observations
    // labelled in [T, E), in the order they were recorded, behind the anchor
    // (report::build_selected_equity_curve on sink OFF). With a sink, immutable
    // interior points stream to scratch and only the last min(W, M + 1) points
    // reach the hook, with that window length; the logical M + 1 stays private.
    // Their count M must equal the native window script
    // count, and a position, fill or account change before T is a failure, never
    // filtered out; each is a coded engine_invariant thrown before the hook.
    void capture_presentation(NativeStrategyHost& engine);
    // Frees and zeroes the capture and its metric equity length and closes both
    // flags. The destructor calls it, and the selected lifecycle will at
    // admission, so a new generation never inherits an old capture.
    void drop_presentation() noexcept;
    // Sink captures keep scalars. Closed rows live in the sealed prefix folds
    // plus the resident ledger; the editable open-lot view is owned separately.
    // Sink OFF keeps its original independently owned arrays.
    ReportC presentation_{};
    std::unique_ptr<TradeC[], internal::ReportTradeRows::Deleter> presentation_open_trades_;
    int presentation_open_trades_len_ = 0;
    bool presentation_sink_trades_ = false;
    // The equity length the metrics read: the engine's recorded point count taken
    // before present_report ran (fill_metrics_section's `n`), which a
    // presentation may leave behind in presentation_.equity_curve_len, the length
    // a report reader sees. On the sink path this is also the logical M + 1,
    // hidden from the hook; the published count subtracts only the window points
    // the hook cut. Published with the capture, only once the capture
    // succeeded, and zeroed with it; the assembly never reads the engine's vector
    // for it. A selected capture's is M + 1: the window anchor and its M
    // observations.
    int64_t presentation_metric_equity_len_ = 0;
    bool presentation_ready_ = false;
    // Whether the capture may be read: granted only after the execution observer
    // has validated, and only by the lifecycle that owns the seal. Report-control
    // state like selected_open_: never hashed, never a broker or trading-state
    // input. Declared last, like the members above, so no member the consumer
    // reads at every point changes offset.
    bool selected_results_open_ = false;
    // The setters' shared gate (set_execution_observer_v1 and
    // set_selected_window_v1), run once their descriptors validated: -2 for an
    // execution contract other than 2, then -3 when a bound consumer is busy.
    // With no consumer bound it binds one through the engine's own
    // execution_consumer() only when `bind_missing` (a descriptor is to be
    // stored), answering -4 if that allocation throws; without it the gate
    // answers 0 and leaves *out null, so a clear of nothing allocates nothing.
    // On 0 a nonnull *out is the consumer to write. Nothing is written here.
    static int gate_selected_setter(NativeStrategyHost* engine, bool bind_missing,
                                    NativeExecutionConsumer** out) noexcept;
    // Whether a setter must refuse as nonquiescent: the consumer is preparing a
    // begin, inside a callback or an input, in an attempt call, running, held
    // by a dispatch, or last observed Executing or Capturing (phase 1 or 2). A
    // persisted Sealed or Results phase alone is not busy. Reads only.
    bool selected_epoch_busy() const noexcept;
    // The observer and selected-window bookkeeping (native_selected_epoch.hpp).
    // Report and control state like selected_open_: never hashed, never a broker
    // or trading-state input. Declared last, like the members above, so no
    // member the consumer reads at every point changes offset.
    NativeSelectedEpoch selected_epoch_{};
    // The host's opaque state (adopt_host_state): dropped by the reset in
    // begin_ready, which a begin reaches only after its final pre-host check has
    // passed (see host_state()). Never read, hashed or recorded by the consumer.
    // Declared last, like the members above, so no member the consumer reads at
    // every point changes offset.
    std::unique_ptr<NativeHostState> host_state_;
    // The selected report's private facts, declared after every member above so
    // none of them changes offset. Report bookkeeping like selected_epoch_: never
    // hashed, never a broker or trading-state input, and no host can write them.
    // A selected generation's buy-and-hold facts, reset at admission: the open of
    // the first chart bar at or after T, and the close of the latest one or of an
    // input behind it. A chart bar has its own prices, which can be others than
    // its inputs'. NaN until the window has one, so an empty selected coverage
    // never borrows a pre-roll price.
    bool selected_has_window_input_ = false;
    double selected_first_open_ = std::numeric_limits<double>::quiet_NaN();
    double selected_last_close_ = std::numeric_limits<double>::quiet_NaN();

    // The selected epoch's lifecycle: the admission, terminal and exit halves
    // that write selected_epoch_.observation. The nine public entries are their
    // only callers (run_simple, run_tf, run_rich, stream_begin, stream_push_bar,
    // stream_push_tick, stream_push_ticks, stream_advance_time, stream_end), and
    // begin_ready admits.
    //
    // A handle is tracked when a window or an observer is pending, or once it has
    // minted an attempt or a generation (a counter is nonzero, and stays so).
    // Every path below is gated on it: a handle that never was opted in keeps
    // its callbacks, their order and its rendered texts exactly as before.
    bool selected_epoch_tracked() const noexcept {
        return selected_epoch_.window_configured || selected_epoch_.observer_registered
            || selected_epoch_.attempt_counter != 0 || selected_epoch_.generation_counter != 0;
    }

    // The exit half, opened FIRST by every public entry, before AttemptScope, so
    // it is destroyed after the AttemptScope and every pump and callback frame
    // have unwound. The constructor records, before the entry runs anything,
    // whether the handle is tracked, whether this call is nested under an
    // attempt, a begin, a callback, an input or a dispatch, and (for a tracked
    // handle) std::uncaught_exceptions(). `allow_live` lets a
    // NORMAL return that leaves the run Running keep its generation open: true
    // for stream_begin and the pushes and the time advance, false for the batch
    // runs and stream_end. The destructor is noexcept and renders, dispatches,
    // allocates and moves a NativeRunSpec never. Its selected-epoch half does
    // nothing for an untracked handle or nested call; outer run exits always
    // detach borrowed bar bindings. Otherwise it closes an epoch that is STILL
    // Executing or Capturing (close_open_epoch_at_exit) and leaves a Sealed or
    // Results one alone, so a refused attempt that merely latched NativeFailed
    // before admission never rewrites an earlier generation.
    class EntryExitGuard {
        NativeExecutionConsumer& c_;
        NativeStrategyHost& engine_;
        const bool tracked_;
        const int uncaught_;
        const bool nested_;
        const bool allow_live_;
        detail::RunCacheDiagnosticsScope cache_diagnostics_scope_;
        detail::TaLookbackScope ta_lookback_scope_;
    public:
        // Inline: stream pushes are per-input entries. Keep the lifecycle
        // guard and the run's allocation-owner binding in the same scope.
        EntryExitGuard(NativeExecutionConsumer& c, NativeStrategyHost& engine,
                       bool allow_live) noexcept
            : c_(c), engine_(engine), tracked_(c.selected_epoch_tracked()),
              uncaught_(tracked_ ? std::uncaught_exceptions() : 0),
              nested_(c.in_attempt_call_ || c.preparing_begin_ || c.in_callback_
                         || c.processing_input_ || c.selected_epoch_.dispatching),
              allow_live_(allow_live), cache_diagnostics_scope_(c.run_cache_diagnostics_),
              ta_lookback_scope_(c.ta_lookback_limit_) {}
        ~EntryExitGuard() {
            if (nested_) return;
            if (tracked_)
                c_.close_open_epoch_at_exit(engine_, std::uncaught_exceptions() > uncaught_,
                                            allow_live_);
            if (!allow_live_ || !c_.running()) {
                engine_.runtime_contexts().end_run();
                if (c_.input_hooks_)
                    c_.input_hooks_->release(c_.host_cleanup_owner_);
                c_.detach_bar_views();
            }
            if (!c_.running()) c_.requests_.leave_to_readers();
        }
        EntryExitGuard(const EntryExitGuard&) = delete;
        EntryExitGuard& operator=(const EntryExitGuard&) = delete;
        bool nested() const noexcept { return nested_; }
    };
    // The reentry barrier of a public entry, checked after the guard and BEFORE
    // AttemptScope in the four begin entries and before stream admission in the
    // other five: while the epoch's `dispatching` is held (a capture or an
    // observer call) it latches dispatch_reentry_refused and answers true, and
    // the entry returns without an AttemptScope, a cache write, clear_rendered or
    // a provider callback. rows_current_ and batch_current_ are not touched.
    bool refuse_dispatch_reentry() const noexcept {
        if (!selected_epoch_.dispatching) return false;
        selected_epoch_.dispatch_reentry_refused = true;
        return true;
    }
    // Mints the latest attempt serial once per outermost batch-run or
    // stream-begin entry of a tracked handle, right after AttemptScope opens:
    // attempt_generation 0 and outcome Refused until admission, owner_serial
    // unchanged. A call over a live stream is a later attempt, not a new
    // generation. At UINT64_MAX it refuses (engine_invariant, rendered here)
    // before the provider is dispatched or anything is reset, and never wraps.
    // False means the entry must return.
    bool mint_attempt(NativeStrategyHost& engine, bool nested);
    // Admission, called by begin_ready right after reset_run_state and the
    // rows_current_/batch_current_ restore: drops the old capture, copies the
    // pending window and the observer flag into the admitted state, mints the
    // generation, makes the latest attempt its owner and opens the epoch
    // (Executing, fault None, Live, boundary not delivered, counts reset), then
    // tells the query fence. Only a tracked handle does anything.
    void admit_selected_generation(NativeStrategyHost& engine) noexcept;
    // The terminal-success helper: the last step of the four success tails
    // (run_simple, run_tf, run_rich, stream_end), after verify_closed_rows and
    // inside their try arms. Nothing for an epoch that is not Executing. For a
    // generation with a window or an observer it captures the presentation once
    // under the dispatch barrier, rechecks the abort, the first cause and the
    // reentry latch, seals, calls the observer once and validates its receipt;
    // only then does the phase become Results and the capture readable. A
    // failure at any step latches the run, closes the epoch (Execution before
    // the seal, AfterExecution after) and leaves no capture. `operation` is the
    // entry's own (Input for the batch runs, Stream for stream_end).
    void terminal_success(NativeStrategyHost& engine, NativeFailureOperation operation);
    // The observer call and its frozen receipt contract (execution_observer.h).
    // True when the receipt validated and boundary_delivered is 1. False after it
    // has latched the failure, closed the epoch AfterExecution and rendered; an
    // earlier cause keeps its code and text.
    bool call_execution_observer(NativeStrategyHost& engine, NativeFailureOperation operation);
    // Closes the open epoch as failed: query evidence sealed, capture dropped,
    // phase Sealed, `fault_stage`, boundary not delivered, and the latest
    // attempt's outcome Aborted (a recoverable abort) or Failed -- only when
    // that attempt owns the epoch. Never renders or allocates.
    void close_epoch_failed(std::uint32_t fault_stage) noexcept;
    // The destructor's work (EntryExitGuard), also noexcept. A defensive close
    // with no failure latched and no error text sets the run failure record to
    // engine_unclassified_error with empty text, which failure_code_of reads, so
    // the closed generation never reports success.
    void close_open_epoch_at_exit(NativeStrategyHost& engine, bool unwinding,
                                  bool allow_live) noexcept;
    // The std::exception catch arms of the nine entries restore processing_input_
    // (false at every try's entry) for tracked and untracked handles. A tracked
    // handle keeps an already latched failure's code and text; an untracked
    // handle runs the existing fail/render statements. fail_unclassified is the
    // catch (...) arm for a tracked handle: engine_unclassified_error. An
    // untracked handle's catch (...) rethrows.
    void fail_from_exception(NativeStrategyHost& engine, NativeFailureOperation operation,
                             const std::exception& error);
    void fail_unclassified(NativeStrategyHost& engine, NativeFailureOperation operation);
    // The two report-routing reads of fill_selected_report. A generation that
    // was admitted with an observer and has closed (Sealed or Results), and a
    // capture that may be read (Results, no fault, ready and open).
    bool observed_epoch_sealed() const noexcept;
    bool capture_readable() const noexcept;

    // Transport lifetime only, not broker state: the attached host releases
    // its borrowed begin array at the outer public exit. Neither address nor
    // callback identity affects matching or the consumed-prefix hash. They
    // remain installed for the host lifetime; nested entries never call them.
    void* host_cleanup_owner_ = nullptr;
public:
    struct InputHooks {
        void (*release)(void*) noexcept;
        SettingEdits* (*settings)(void*);
        void (*memory)(const void*, const detail::MemoryRun&, detail::MemoryParts&);
        // The order machine of the host, once one of its names did not fit into its string.
        order_machine::Machine* (*book)(void*) noexcept;
    };
    SettingEdits* pending_settings() {
        return input_hooks_ ? input_hooks_->settings(host_cleanup_owner_) : nullptr;
    }
    // The smallest total for the stores, and the total that is set or the sum
    // of the sizes in force.
    std::pair<std::size_t, std::size_t> store_sizes() const;
    // What the next run holds outside its stores (memory_plan.cpp).
    detail::MemoryParts memory_parts(const NativeStrategyHost& engine, const detail::MemoryRun& run) const;
private:
    // The most that this run holds on the heap for its orders, its lots and their exits, and
    // beside their tables for their names (memory_plan.cpp).
    detail::LiveMemory::Limits living_limits(const NativeStrategyHost& engine, int bars) const;
    // The names of a run with such a limit: whose they are (null: nobody has a long one),
    // to count them, and to make room for them.
    order_machine::Machine* named_book() const;
    void count_names(const NativeStrategyHost& engine, detail::LiveMemory& living) const;
    void settle_names(NativeStrategyHost& engine, detail::LiveMemory& living);
    // When memory ran out and the names are why: the sentence that says so. Else empty.
    std::string names_failure(const NativeStrategyHost& engine, const std::exception& error) const;
    // A bar is over: the journal's rows that nobody reads go, and the pages of the work file.
    void leave_bar(NativeStrategyHost& engine) {
        retire_journal();
        if (auto* living = detail::LiveMemory::current(); living && living->counts_names())
            settle_names(engine, *living);
        detail::LiveMemory::end_bar();
    }
    const InputHooks* input_hooks_ = nullptr;

    // Selected E records have already been emitted at capture.
    // Output bookkeeping, like presentation_ready_: not hashed and never read
    // by a broker decision, a continuation fold or the source adapter. Reset
    // with the presentation; appended so every pre-existing member keeps its
    // offset. The selected metrics source is the presented scratch region;
    // no captured equity array or per-read equity allocation is needed.
    bool presentation_sink_equity_written_ = false;
    bool capture_selected_sink(NativeStrategyHost& engine);
    // Report-only ownership, like presentation_: never a broker decision or
    // continuation input. Admission/drop releases the previous run's file.
    std::unique_ptr<report_sink::ScratchCurveWriter> presentation_metric_curve_;
    metrics::SpillCurve make_selected_metric_curve() const;
    // Explicit release, separate from the input cleanup at run end.
    void (*host_results_release_)(void*) noexcept = nullptr;
    // The busy refusal belongs to the C call, not to the active run.
    mutable bool cabi_run_results_release_refused_ = false;
public:
    void set_host_cleanup(void* owner, const InputHooks& hooks,
                          void (*release_results)(void*) noexcept) noexcept {
        host_cleanup_owner_ = owner;
        input_hooks_ = &hooks;
        host_results_release_ = release_results;
    }

    // Projection judges the host's pending context without publishing it via
    // bar_views(), which is active-only. No installed host surface changes.
    NativeRunSpecValidation normalize_projected_spec(NativeRunSpec& spec) const noexcept {
        return native_bar_views_v1::normalize_native_run_spec(spec, pending_bar_views_.context());
    }

    // The V1/V2 amendment (10-18 19:24), changes 1-2:
    // staging only replaces pending descriptors/source. It never judges the
    // lifecycle or changes active state; only an applied configure binds and
    // judges pending data against candidate metadata. Refused configure or
    // unwound begin preparation discards it. No Ready restaging; all existing
    // lifecycle outcomes remain configure's responsibility.
    // Copy nullable descriptors/table, never bar/close arrays. Descriptor
    // allocation throws std::bad_alloc with the prior pending slot preserved.
    // Nonzero count with a null table throws coded engine_invariant.
    void stage_instrument_feed_views(const NativeInstrumentFeedView* const* views,
                                     std::size_t count);
    template<class Read>
    void stage_instrument_feed_rows(std::size_t count, Read read) {
        const auto budget = requests_.instance_->configured.feed_cache_bytes;
        detail::ScratchArray<std::optional<NativeInstrumentFeedView>> descriptors(
            count, budget, {}, {}, detail::Store::feeds);
        detail::ScratchArray<const NativeInstrumentFeedView*> slots(
            count, budget - descriptors.resident_bytes(), {}, {}, detail::Store::feeds);
        for (std::size_t i = 0; i < count; ++i) {
            descriptors[i] = read(i);
            slots[i] = descriptors[i] ? &*descriptors[i] : nullptr;
        }
        descriptors.discard_pages();
        slots.discard_pages();
        pending_bar_views_.descriptors.swap(descriptors);
        pending_bar_views_.slots.swap(slots);
    }
    // Transfer exclusive ownership to the pending slot; null clears it and
    // replacement destroys its old pending source, without touching active
    // bindings. Binding checks source metadata through the normalizer. A
    // lower-path source bound at stream_begin is engine_invariant.
    void stage_lower_path_source(std::unique_ptr<NativeLowerPathSource> source) noexcept;
    // Allocation-free query of the active binding in Ready/Running: bound
    // descriptors/source and the kernel's current segment. Empty when nothing
    // is bound and after detachment; the pending slot is never visible.
    // Borrowed pointers expire on replacement/detachment/destruction. A Ready
    // binding already detached is engine_invariant at admit_public_begin.
    NativeBarViews bar_views() const noexcept;

    // Internal live reader: same stream ownership/reentry gates, with owning
    // array suffixes and runner-owned folds instead of an owning full report.
    static report::LiveReportPatch fill_live_report_patch(
        const NativeStrategyHost& engine, LiveReportAccumulator& accumulator,
        std::uint64_t input_index, bool final_input);
    std::size_t spilled_rows() const noexcept { return requests_.spilled_count(); }

    // A warning first raised while the run is executing: recorded under the
    // same site-and-code key as record_run_warning, so a repeat adds nothing,
    // and the array is rendered again when the key is new.
    void record_live_run_warning(int site_id, std::string code, std::string args_json);
    // The same for arguments that grow with the run. `arguments` writes them
    // in pieces of any size, straight to the warning's scratch file, and is
    // not called for a repeat.
    using RunWarningArguments =
        std::function<void(const std::function<void(std::string_view)>& write)>;
    void record_live_run_warning(int site_id, const std::string& code,
                                 const RunWarningArguments& arguments);
    // Whether the run has said that already.
    bool has_run_warning(int site_id, const std::string& code) const;
    // Takes that warning back, if the run has it: another one tells the same and more.
    void withdraw_run_warning(int site_id, const std::string& code);
    // The last bar before the trading day of `stamp`: its opening, the end of its chart
    // bar, and its trading date in days from 1 January 1970. None on hours round the clock.
    // A reader with a history of its own names the bar it read before as `previous`.
    struct LastBar {
        std::int64_t open_ms, end_ms, date;
    };
    std::optional<LastBar> last_bar_before(const BacktestEngine& engine, std::int64_t stamp,
                                           std::optional<std::int64_t> previous = std::nullopt) const;
    // A request's bar was still open after the last bar of `date`, and came with the first
    // bar of the next day. The run counts such dates in one warning for each request.
    void count_late_end(int site_id, const std::string& timeframe, std::int64_t date);
    // Counts so if the bar at `stamp`, which a request's aggregator has just taken, was
    // that first bar. Looks nothing up unless it ended a requested bar it isn't in itself.
    void note_late_end(const BacktestEngine& engine, int site_id, const std::string& timeframe,
                       const TimeframeAggregator& aggregator, const AggregatedBar& result,
                       std::int64_t stamp, std::optional<std::int64_t> previous = std::nullopt) noexcept {
        if (result.earlier_completion
            || (result.is_complete && aggregator.is_active()
                && aggregator.current().timestamp != result.bar.timestamp))
            look_for_late_end(engine, site_id, timeframe, aggregator, stamp, previous);
    }
    // An entry or a plain order asks for its money once, at its call or at its fill. One that the
    // account can't pay is refused whole, there or behind a yes of its call at its fill. The run
    // counts both in one warning, with what the first one refused needed and what was free for it.
    // `bar_open_ms`: the opening of the chart bar.
    void count_asked() noexcept;
    void count_unpaid(std::int64_t bar_open_ms, const order_machine::Unpaid& unpaid) noexcept;
    // An entry or a plain order of a script whose size, `quantity`, came to less than the `smallest`
    // quantity of the symbol opens nothing. The run counts these in a warning of their own.
    void count_small(std::int64_t bar_open_ms, double quantity, double smallest) noexcept;
    // The instant a fixed clock observes an input at: its label `stamp_ms`, moved onto traded
    // time of this run's calendar and never past `horizon_ms`, the end of what the input is
    // accepted for. `eligible_open_ms` is the first traded instant of the input's slot. For a
    // host whose own series keep a fixed clock (defined at the end of the source file).
    std::int64_t fixed_clock_seat(std::int64_t stamp_ms, std::int64_t eligible_open_ms,
                                  std::int64_t horizon_ms) const;

    // A request's trigger up to the present turn, worked out when it is read. A handle that
    // is not live has none. `likely`: so many orders of the queue stand ahead of this one, for
    // a reader that goes through them all and has counted them (in_queue).
    native_order::TriggerState trail_now(const native_order::LiveRequest& live,
                                         std::size_t likely = std::string::npos) const;
    std::optional<native_order::TriggerState> trail_now(const native_order::RequestHandle& target) const;
    // What it has left to execute, as whoever asks sees it. `likely` as above.
    native_order::RemainingProjection remaining_now(const native_order::LiveRequest& live,
                                                    std::size_t likely = std::string::npos) const;
    // A child that waits for its parent isn't in the machine's queue yet.
    static bool in_queue(const native_order::LiveRequest& live) noexcept {
        return !std::holds_alternative<native_order::Wait>(live.authority);
    }

    void set_scratch_live_order_ids_limit(std::uint64_t limit) noexcept {
        scratch_live_order_ids_limit_ = limit;
    }

    // How far this run's own lists may grow.
    const detail::ListLimits& list_limits() const noexcept { return *list_limits_; }
    // What this kind of host has where its caller chose nothing. The host's
    // constructor states it; a host that states nothing has no bounds.
    void set_usual_list_limits(std::uint64_t array, std::uint64_t matrix,
                               std::uint64_t map) noexcept {
        list_limits_->array.usual = array;
        list_limits_->matrix.usual = matrix;
        list_limits_->map.usual = map;
    }

private:
    void look_for_late_end(const BacktestEngine& engine, int site_id, const std::string& timeframe,
                           const TimeframeAggregator& aggregator, std::int64_t stamp,
                           std::optional<std::int64_t> previous) noexcept;
    // Counts a call of the program so that was taken, or one that was refused, if it was for the money.
    void count_asked_call(const std::optional<NativeOrderLink::Quote>& quoted) noexcept;
    void count_unpaid_call(const std::optional<NativeOrderLink::Quote>& quoted,
                           std::optional<native_order::RequestRejectReason> reason) noexcept;
    // Brings the list of warnings up to the counted dates before somebody reads it.
    void tell_late_ends();
    // And up to the counted entries.
    void tell_unpaid();
    void tell_small();
    // Starts the run's list of warnings with what its hours leave open.
    void begin_run_warnings() noexcept;
    std::uint64_t scratch_live_order_ids_limit_ = 0;
    const std::int64_t ta_lookback_limit_ = detail::ta_lookback_limit();
    // The admitted book keeps its cap when the host stages the next run.
    std::uint64_t run_live_order_ids_limit_ = 0;
    // The stretch of quiet bars the pump is in, and the point of the call in which quiet bars
    // are still owed. Call-stack state, folded into nothing.
    Stretch* stretch_ = nullptr;
    const NativeCurrentPointView* called_ = nullptr;
    // As long as `fill_passed_` says so. It is large, so it lies behind all that every bar reads.
    std::optional<AppliedNotification> passed_fill_;
    // Hours can go on for a while behind a close, as 0845-1345E0845-1346 do. What trades there belongs to the last row
    // in front of that close, and over history the two are one row when the run begins (join_rows_behind_close). Live
    // they come one after the other. So the first one waits at the stream's entry until the hours are over by the
    // feed's own word, and the run gets one row, too. Nothing behind that entry hears of it.
    struct LateRows {
        bool joins = false;        // whether the run reads its history so
        bool at_closes = false;    // whether such a row has come behind the last close of a day, over history or live,
        bool at_breaks = false;    // and whether one has come in front of a break
        std::optional<Bar> held{}; // the row that waits, with those that have joined it
        std::int64_t told_ms = 0;  // how late it is by then

        bool any() const noexcept { return held || at_closes || at_breaks; }
        template <class Fold> void fold(Fold& f) const {
            f.s("late-rows/v1");
            f.b(at_closes);
            f.b(at_breaks);
            f.b(held.has_value());
            if (!held) return;
            for (const double value : {held->open, held->high, held->low, held->close, held->volume}) f.d(value);
            f.i(held->timestamp);
            f.i(told_ms);
        }
    };
    LateRows late_rows_;
    std::optional<native_calendar::BarBeforeClose> bar_before_close(const NativeStrategyHost&, std::int64_t ms) const;
    // Whether the last row in front of this close waits: once a row has come behind a close of this kind. A feed can
    // send none there, and then no order may wait. Announced closing prints don't say it, for the hours hold them.
    bool waits_for_late_rows(const NativeStrategyHost&, std::int64_t close) const;
    void note_late_row(const NativeStrategyHost&, std::int64_t close);
    // Behind the warmup: what the rows that the caller handed in, `given`, have shown, and how late it is.
    void begin_late_rows(const NativeStrategyHost&, const NativeBeginArgs& given);
    // Takes a finished live row that lies in front of such a close or behind it: whether that went well. Nothing where
    // the row has nothing to do with one.
    std::optional<bool> take_beside_close(NativeStrategyHost&, const Bar& bar);
    bool hold_row(NativeStrategyHost&, const Bar& row, std::int64_t told);
    // Whether a row waits on when the feed has told this time.
    bool waits_on(const NativeStrategyHost&, std::int64_t told);
    // Gives the row that waits to the run, if there is one.
    bool give_held_row(NativeStrategyHost&);
    // Gives a finished live row to the run. `told`: how late it is with it, where the row doesn't say it by itself.
    bool take_live_row(NativeStrategyHost&, const Bar& row, std::optional<std::int64_t> told = std::nullopt);
    // When the newest row is over, a finished one that the caller has stamped so. The hours' own bars tell it, unless
    // the list of all trading days opens the day beside them, as an evening at 18:00 behind hours from 9:15 on. A row
    // lasts as long as every other one then, up to the close of that day.
    std::int64_t end_of_newest_row(const NativeStrategyHost&, std::int64_t stamp) const;
    // When trading ends on the date at `ms`, one that the hours leave out, such as a Saturday: where the list of all
    // trading days ends it, else at `close`. None without a `close`.
    static std::optional<std::int64_t> close_by_list(const SessionDates& trading_days, std::int64_t ms,
                                                     std::optional<std::int64_t> close);
    // Whether the usual hours trade at `ms` though the day is over there, by hours of its own or by the list of all
    // trading days. No bar is due then, but one that comes is taken.
    bool beside_own_hours(const SessionDates& trading_days, std::int64_t ms) const;
    // Whether the chart's bar `bar` still goes on at `ms`, behind its end by the hours. Hours with a comma, or in
    // several entries, end the last bar of a day at their close. What the list of all trading days lets trade there
    // belongs to it all the same, up to where the next bar opens on the grid.
    bool goes_on_at(const NativeStrategyHost&, const native_calendar::NativeInterval& bar, std::int64_t ms) const;
    // Such a bar with all that it can still take, for live trades: their row goes on in the same way. Every other bar
    // stays as it is.
    native_calendar::NativeInterval with_listed_rest(const NativeStrategyHost&,
                                                     const native_calendar::Timeframe& timeframe,
                                                     const native_calendar::NativeInterval& bar) const;
    // The row that live trades are making, up to where it ends. None before its first trade.
    std::optional<native_calendar::NativeInterval> forming_row(const NativeStrategyHost&) const;

public:
    // The first close from the newest input on, within a week, behind which the hours go on and where nothing waits
    // (LateRows), for no row has shown that one comes there. None on rows of days or longer.
    std::optional<native_calendar::BarBeforeClose> close_without_late_rows(const NativeStrategyHost&) const;
    // On rows of days: the first day off, within a year, in front of the last day of a chart bar. If the feed stamps that
    // last day with the evening on which the day off would open, the bar doesn't end with its row: it waits for the next
    // one, or for a time that is told. The date, in days since 1970-01-01.
    std::optional<std::int64_t> day_off_before_waiting_bar(const NativeStrategyHost&) const;
    // On a chart whose bars are put together within the day: the first date on which the usual hours trade and that the
    // list of all trading days has in the day of a later one, with that one, unless that day is over. The list doesn't
    // say when trading stops there. None where the later one has hours of its own that do. Both in days since 1970-01-01.
    std::optional<std::pair<std::int64_t, std::int64_t>> date_in_later_day(const NativeStrategyHost&) const;
    // Whether this begin only makes room for a saved run.
    bool loads_saved_run() const noexcept { return load_bars_ != nullptr; }
};

// Selected-sink presentation borrows only this many final points. The logical
// metric length and the published count belong to the capture, never ReportC.
inline constexpr std::int64_t kSelectedPresentationWindowPoints =
    report::PresentationCaptureWindow::kPoints;

inline NativeExecutionConsumer& as_native_consumer(IExecutionConsumer& consumer) {
    auto& native = static_cast<NativeExecutionConsumer&>(consumer);
    native.note_question();
    return native;
}

inline const NativeExecutionConsumer& as_native_consumer(const IExecutionConsumer& consumer) {
    const auto& native = static_cast<const NativeExecutionConsumer&>(consumer);
    native.note_question();
    return native;
}

// A forward walk of the kernel's script-bucket preview. Independent cursors
// let a scheduler consume inputs while a state hash follows a shorter prefix.
// The configuration and current aggregator are O(1); no input flags are held.
class ScriptBucketCursor {
public:
    // A generated period must open inside the supplied history. Use the
    // same admission for chart population, completion and execution.
    static bool includes_open(const std::shared_ptr<TimeframeAggregator::PeriodSource>& source,
                              std::int64_t first_ms, std::int64_t open_ms) noexcept {
        return !source || open_ms >= first_ms;
    }

    struct Flags {
        unsigned char complete = 1U;
        unsigned char boundary = 0U;
    };

    // What follows an input, as the cursor's holder knows it: the open of the input after the
    // one at `position`, if known. A cursor given one tells a fixed-width
    // aggregator that open, so a bucket no later input falls in ends at a session break while
    // one that still takes inputs after the break runs on to its own end. Without one the
    // aggregator is told nothing, as it was before, and waits in both cases.
    struct After {
        std::optional<std::int64_t> (*open)(const void* holder, std::size_t position);
        const void* holder;
    };

    // `trading_days`: the run's list of all of them where it moves a bar (days_across_bars).
    explicit ScriptBucketCursor(const NativeRunSpec&,
        std::shared_ptr<TimeframeAggregator::PeriodSource> source = {},
        std::int64_t first_ms = 0, std::optional<std::int64_t> last_ms = std::nullopt,
        After after = {}, const SessionDates* trading_days = nullptr);
    Flags next(const Bar&);
    void reset();
    std::size_t position() const noexcept { return position_; }
    Flags last() const noexcept { return last_; }
    // Whether no flag has completed yet the bar of the last input, one within a day.
    bool pending() const { return aggregator_.has_pending_partial(); }

private:
    std::string script_tf_;
    std::string input_tf_;
    std::string timezone_;
    std::string session_;
    // The calendar of these hours. Each completed bucket asks it once more.
    internal::CalendarBinding calendar_;
    TimeframeAggregator aggregator_;
    // Which of the inputs to come only merge, as the last full step found it,
    // and what of the calendar that rests on.
    MergeRange merges_;
    internal::CalendarMark mark_;
    std::shared_ptr<TimeframeAggregator::PeriodSource> source_;
    std::int64_t first_ms_ = 0;
    std::optional<std::int64_t> last_ms_;
    After after_{};
    std::size_t position_ = 0;
    Flags last_{};
    bool several_ = false;  // a chart of several weeks or months
    int seconds_ = 0;       // how long a bar of a chart within the day lasts, else 0
    // The dates with hours of their own and, on a chart of whole days, the days off and the list
    // of all trading days, null where the run has none. Every walk counts them alike, whichever
    // dates its caller has in force. A day off that trades is noted as the walk comes to it.
    struct OwnHours {
        SymInfo symbol;
        const SessionDates* trading_days = nullptr;
        std::optional<native_calendar::SessionCalendar> calendar;
        internal::EarlyOpenings kept;
    };
    std::shared_ptr<OwnHours> own_hours_;
};

}  // inline namespace engine_script_run_v23
}  // namespace pineforge

// Runtime-private selected metric entry points. The two sources
// share the report fold; the source owns/borrows its storage for the whole call.
// equity_len is the pre-presentation M + 1, observation_count is M, even when
// the host publishes a shorter curve. No presentation or timezone lock is held
// by the caller. These overloads allocate no curve and retain no source state.
namespace pineforge::internal {

void compute_selected_report_metrics(
    pf_metrics_t& result, const TradeC* trades, int trades_len,
    const metrics::ArrayCurve& curve, std::int64_t equity_len,
    double net_profit, double initial_capital, const std::string& chart_timezone,
    double first_window_open, double last_window_close,
    std::int64_t bars_in_market, std::int64_t observation_count,
    const metrics::EquityExtremes* path = nullptr);

void compute_selected_report_metrics(
    pf_metrics_t& result, const TradeC* trades, int trades_len,
    const metrics::SpillCurve& curve, std::int64_t equity_len,
    double net_profit, double initial_capital, const std::string& chart_timezone,
    double first_window_open, double last_window_close,
    std::int64_t bars_in_market, std::int64_t observation_count,
    const metrics::EquityExtremes* path = nullptr, std::size_t trade_window = 0,
    const double* closing_equity = nullptr, const metrics::FirstFill* fill = nullptr,
    bool count_open_rows = true,
    order_action::Arithmetic how = order_action::Arithmetic::Plain);

}  // namespace pineforge::internal
