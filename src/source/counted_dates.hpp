#pragma once

// The periods of one or several days, of weeks or months on a market that
// lists its trading days. The list decides where it reaches, the ordinary
// count (multi_day_periods.hpp) everywhere else. That one goes on from the
// list's last day, also inside the period in which the list ends. A run and
// the plan of a range count by this one rule.

#include "multi_day_periods.hpp"

#include <pineforge/engine.hpp>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <utility>

namespace pineforge::source {

/// Beyond the list, the dates that the feeds hold count if the run was told no
/// day off and no bar spans several dates, else the scheduled ones. Hours for a
/// single date list no day off. That date itself counts, held or not
/// (has_own_hours).
inline bool held_dates_count(const MultiDayFeeds& feeds, const SessionHolidays& told,
                             const std::string& input_tf) {
    return told.empty()
        && (feeds.daily_chart || feeds.n_aux || !tf_is_daily_or_higher(input_tf));
}

/// `Market` lends the symbol's lists: scope() puts them in force for one
/// question, symbol() holds the days off and the hours of single dates,
/// trading_days() is the list of all days, hours() the parsed usual hours or
/// null, last_bar() the last bar that the dates were counted with, and
/// note_live() notes the date of a live row.
template <class Market>
class CountedDates final : public TimeframeAggregator::PeriodSource {
    using Source = TimeframeAggregator::PeriodSource;
    using Days = internal::TradingCalendarScope;

public:
    CountedDates(const OwnedAllocator<CountedDates>& allocation, const Market& market,
                 native_calendar::Timeframe tf, std::shared_ptr<Source> ordinary, bool by_daily_bars = false)
        : allocation_(allocation), market_(market), tf_(std::move(tf)), ordinary_(std::move(ordinary)),
          last_bar_(market_.last_bar()), by_daily_bars_(by_daily_bars) {}
    bool stamp_at(int64_t ms, int64_t& stamp, bool& last) override {
        [[maybe_unused]] const auto scope = market_.scope();
        ms = filed_open(ms);
        int64_t next = 0;
        if (!listed(ms, stamp, next)) {
            if (!ordinary_->stamp_at(ms, stamp, last)) return false;
            stamp = opened(stamp);
            return true;
        }
        last = false;
        return true;
    }
    bool period_bounds(int64_t ms, int64_t& open, int64_t& next) override {
        [[maybe_unused]] const auto scope = market_.scope();
        ms = filed_open(ms);
        if (listed(ms, open, next)) return true;
        if (!ordinary_->period_bounds(ms, open, next)) return false;
        open = opened(open);
        next = opened(next);
        return true;
    }
    std::optional<int64_t> traded_behind(int64_t stamp) const override {
        [[maybe_unused]] const auto scope = market_.scope();
        return ordinary_->traded_behind(stamp);
    }
    bool note_live(int64_t ms) override { return market_.note_live(ms); }
    std::optional<int64_t> last_date(int64_t ms) override {
        [[maybe_unused]] const auto scope = market_.scope();
        return ordinary_->last_date(filed_open(ms));
    }
    int64_t last_stamp() const override { return ordinary_->last_stamp(); }
    std::size_t stamps_held() const override { return ordinary_->stamps_held(); }
    void observe_owned_storage(OwnedStorage& out) const override {
        if (!out.visit(*this)) return;
        allocation_.observe_owned_storage(out);
        if (!allocation_.contains(this, sizeof(*this)))
            out.incomplete(OwnedStorageUnsupported::allocator);
        observe_owned_members(out, tf_.literal());
        pineforge::observe_owned_storage(out, *ordinary_);
    }

private:
    // Trading on a listed day off is on file with the next date that trades. So is what
    // comes behind it, ahead of the hours that this date has of its own. What comes
    // before that trading still belongs to the day before.
    int64_t filed_open(int64_t ms) const {
        const auto &tz = market_.symbol().timezone, &session = market_.symbol().session;
        const auto told = Days::corrected_day(ms, tz, session);
        const auto day = told || !by_daily_bars_ ? told : Days::day_off_by_bar(ms, tz, session);
        if (!day || (!day->carried && day->bounds.open <= ms)) return ms;
        return Days::early_open(ms, tz, session, day).value_or(day->bounds.open) <= ms ? day->filed_at : ms;
    }
    // The dates were counted with the bars up to `last_bar_`. A live run goes on after
    // them, and trading on a listed day off can open a later period before its hours do.
    int64_t opened(int64_t open) const {
        const auto &tz = market_.symbol().timezone, &session = market_.symbol().session;
        if (open <= last_bar_ || !Days::corrects_days(tz, session)) return open;
        const auto at = session_covered_instant_ms(open, tz, session);
        const auto early = Days::early_open(at, tz, session, Days::corrected_day(at, tz, session));
        const auto first = std::min(open, early.value_or(open));
        return by_daily_bars_ ? multi_day_detail::opens_with_day_off(first, open, tz, session) : first;
    }
    bool listed(int64_t ms, int64_t& open, int64_t& next) {
        const SessionDates& dates = market_.trading_days();
        const native_calendar::SessionCalendar* hours = market_.hours();
        if (dates.empty() || !hours) return false;
        const auto it = std::upper_bound(dates.begin(), dates.end(), ms,
            [](int64_t t, const auto& row) { return t < row.first; });
        if (it == dates.begin()) return false;
        const auto bounds = dated_period(dates, (it - 1)->first, tf_, hours->timezone(), hours->literal());
        if (!bounds) return false;
        const auto after = std::lower_bound(it, dates.end(), bounds->close,
            [](const auto& row, int64_t end) { return row.first < end; });
        if (after != dates.end()) next = after->first;
        else if (!next_by_hours(ms, *bounds, next)) return false;
        open = bounds->open;
        return true;
    }
    // Behind the list's last day the hours open the next one, on a chart of single days. This last day can open
    // with a night that the hours count for a day off behind it, and it holds that night all the same. Several
    // days ask the list by themselves, and a week or a month goes on behind it. Asked once: the ordinary count
    // starts anew for a time before the one that it was asked last.
    bool next_by_hours(int64_t ms, const SessionPeriod& last_day, int64_t& next) {
        if (tf_.unit() != native_calendar::TimeframeUnit::Day || tf_.count() != 1) return false;
        constexpr auto never = std::numeric_limits<int64_t>::min();
        if (behind_list_.first != last_day.close) {
            int64_t open = 0;
            const bool known = ordinary_->period_bounds(last_day.close - 1, open, next);
            behind_list_ = {last_day.close, known ? next : never};
        }
        next = behind_list_.second;
        return ms < next;
    }
    OwnedAllocator<CountedDates> allocation_;
    Market market_;
    native_calendar::Timeframe tf_;
    std::shared_ptr<Source> ordinary_;
    int64_t last_bar_;
    bool by_daily_bars_;  // as in MultiDayFeeds
    std::pair<int64_t, int64_t> behind_list_{};  // the close of the list's last day, and the next opening
};

}  // namespace pineforge::source
