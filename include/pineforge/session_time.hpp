#pragma once
#include <cstdint>
#include <ctime>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pineforge {

// Local civil dates in the instrument's own time zone, in supplied order.
using SessionCorrections = std::vector<std::pair<std::int32_t, std::string>>;
using SessionHolidays = std::vector<std::int32_t>;

inline bool valid_session_date(std::int32_t date) noexcept {
    if (date < 10000101 || date > 99991231) return false;
    const int year = date / 10000, month = date / 100 % 100, day = date % 100;
    if (month < 1 || month > 12 || day < 1) return false;
    constexpr int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    return day <= days[month - 1] + (month == 2 && leap);
}

inline std::int32_t parse_session_date(std::string_view text) noexcept {
    if (text.size() != 8) return 0;
    std::int32_t date = 0;
    for (char c : text) {
        if (c < '0' || c > '9') return 0;
        date = date * 10 + (c - '0');
    }
    return valid_session_date(date) ? date : 0;
}

// Whether the hours of a date are the word DAYOFF, in any case and with blanks around it or not. A list of single days
// can write a day off so.
inline bool names_day_off(std::string_view hours) noexcept {
    constexpr std::string_view word = "DAYOFF", blanks = " \t\r\n";
    const auto first = hours.find_first_not_of(blanks);
    if (first == hours.npos || hours.find_last_not_of(blanks) - first + 1 != word.size()) return false;
    for (std::size_t i = 0; i < word.size(); ++i) {
        const char letter = hours[first + i];
        if ((letter >= 'a' && letter <= 'z' ? letter - 'a' + 'A' : letter) != word[i]) return false;
    }
    return true;
}

// Puts the dates which that word calls a day off among the days off, wherever a symbol's dates come in.
inline void take_days_off(SessionCorrections& corrections, SessionHolidays& holidays) {
    for (auto row = corrections.begin(); row != corrections.end();) {
        if (!names_day_off(row->second)) {
            ++row;
            continue;
        }
        holidays.push_back(row->first);
        row = corrections.erase(row);
    }
}

// The days that a symbol lists, as far as `counts` takes their dates.
template<class Sink, class Symbol, class Counts>
inline void hash_listed_days(Sink& f, const Symbol& symbol, const Counts& counts) {
    std::uint64_t own = 0, off = 0;
    for (const auto& row : symbol.session_corrections) own += counts(row.first) ? 1 : 0;
    for (const auto date : symbol.session_holidays) off += counts(date) ? 1 : 0;
    f.u(own);
    for (const auto& row : symbol.session_corrections) {
        if (!counts(row.first)) continue;
        f.u(row.first);
        f.s(row.second);
    }
    f.u(off);
    for (const auto date : symbol.session_holidays)
        if (counts(date)) f.u(date);
}

// With `days` false the listed days add nothing. The state of a run leaves them out
// here and folds each of them once a later trading day has come.
template<class Sink, class Symbol>
inline void hash_symbol_metadata(Sink& f, const Symbol& symbol, bool days = true) {
    if (!symbol.regular_hours.empty() || !symbol.extended_hours.empty()) {
        f.s("symbol-session-hours/v1");
        f.s(symbol.regular_hours);
        f.s(symbol.extended_hours);
    }
    const bool listed = days
        && !(symbol.session_corrections.empty() && symbol.session_holidays.empty());
    if (symbol.country.empty() && !listed) return;
    f.s("symbol-local-dates/v1");
    f.s(symbol.country);
    hash_listed_days(f, symbol, [listed](std::int32_t) { return listed; });
}

// TradingView accepts fixed-offset names like "GMT+1" / "UTC-5" with the
// human-readable sign convention. POSIX TZ strings use the opposite sign, so
// engine code that calls setenv("TZ", ...) must normalize through this helper.
std::string normalize_timezone_for_posix(const std::string& tz);

// ---------------------------------------------------------------------------
// Timeframe bucket open / close for a bar timestamp (the `time(timeframe,
// session?, timezone?)` and `time_close(...)` family a source frontend lowers
// to).
// Returns Unix milliseconds, or na<int64_t>() when the bar is outside the
// requested session (TradingView semantics for filtered sessions).
//
// `syminfo_tz` is the symbol's exchange timezone (Pine `syminfo.timezone`;
// codegen passes `syminfo_.timezone`). It is the DEFAULT zone the `session`
// window is interpreted in when `tz` is empty — Pine reads a tz-less session
// in the exchange timezone, not UTC. An explicit `tz` always wins. Under a
// D/W/M `tf` a valid `session` is its own bar, in that zone (see the
// symbol-clock forms below); without one the D/W/M open/close is the
// explicit `tz`'s calendar, else UTC's, exactly as before. An empty
// `syminfo_tz` reproduces the historical UTC session default byte-for-byte.
//
// Feature macro: generated code tests this to decide whether the trailing
// `syminfo_tz` argument exists, so one transpiler output compiles against
// both this header and older ones (`PF_PINE_TIME_SYMINFO_TZ_ARG(x)` in the
// emitted prelude expands to `, (x)` only when it is defined).
// ---------------------------------------------------------------------------

#define PF_PINE_TIME_HAS_SYMINFO_TZ 1

int64_t timeframe_time(int64_t bar_ms,
                       const std::string& tf,
                       const std::string& session,
                       const std::string& tz,
                       const std::string& chart_tf,
                       const std::string& syminfo_tz = std::string());

int64_t timeframe_time_close(int64_t bar_ms,
                             const std::string& tf,
                             const std::string& session,
                             const std::string& tz,
                             const std::string& chart_tf,
                             const std::string& syminfo_tz = std::string());

// Symbol-clock forms. `sym_tz` / `sym_session` are Pine's syminfo.timezone
// and syminfo.session (the engine's runtime overrides). For a D/W/M `tf`
// called WITHOUT a valid session argument the returned open / close is the
// symbol's daily/weekly/monthly bar (17:00 ET for forex, 09:30 ET for
// regular equity hours, 00:00 UTC on a 24x7 UTC symbol — see
// session_period_open_ms in timeframe.hpp). As recorded on TradingView,
// a valid `session` defines the bar on every chart. Use the explicit
// `tz` if present, otherwise `sym_tz`, falling back to UTC.
// Each D bar runs from the first window's open to the last window's close.
// `time("D", "1700-2400", "America/New_York")` opens at 17:00 New York;
// `time("D", "0000-2359", "America/New_York")` opens at local midnight.
// A time outside every D bar reads na. A W or M bar, or a bar of several
// days counted from 1 January, opens on its first session day and never
// reads na. Its time_close is the next bar's open on an intraday chart
// and the last session day's close on a daily-or-higher chart.
// An intraday `tf` without a session argument is the symbol's
// day-stamp-anchored HTF grid bucket (session_intraday_bucket_open_ms in
// timeframe.hpp — the grid request.security aggregates on). As recorded
// on TradingView over 2025-04-01..07-01, time("60") gives 09:30 / 10:30 /
// .. / 15:30 ET, and time("240") gives 09:15 / 13:15 IST or a 4h grid
// from 17:00 ET. The five-argument forms stay on the epoch grid.
// On a day that the run lists, the bars count from that day's own opening
// (TradingCalendarScope::listed_bar in timeframe.hpp).
// With a session argument it is the session's own grid: tf bars from each
// window's open, the last cut at its close (time("240", "1800-1700") on
// OANDA:XAUUSD opens at 18:00 ET, time(timeframe.period, "0930-1600") on
// BINANCE:BTCUSDT 60 at 09:30), na outside every window.
// With a `tz` and no session these forms read the symbol's usual hours in that zone, as if the call had written
// them: neither its holidays nor its early closes count. Hours with a night apart in front of the day, as in
// "1500-0500,0845-1345", stay on the symbol's clock. For D/W/M the five-argument forms read the zone's own days.
// "2D" without a session or a `tz` is a single day here: only a run counts it (PineStrategyHost::pine_time).
//
// Feature macro: generated code tests this to decide whether the trailing
// (sym_tz, sym_session) pair exists (`PF_PINE_TIME_SESSION_DAY_ARGS(tz, s)`
// in the emitted prelude expands to `, tz, s` only when it is defined, so
// the same generated.cpp collapses to the 5-arg call on older engines).
#define PF_PINE_TIME_HAS_SESSION_DAY 1

int64_t timeframe_time(int64_t bar_ms,
                       const std::string& tf,
                       const std::string& session,
                       const std::string& tz,
                       const std::string& chart_tf,
                       const std::string& sym_tz,
                       const std::string& sym_session);

int64_t timeframe_time_close(int64_t bar_ms,
                             const std::string& tf,
                             const std::string& session,
                             const std::string& tz,
                             const std::string& chart_tf,
                             const std::string& sym_tz,
                             const std::string& sym_session);

// ---------------------------------------------------------------------------
// Low-level session helpers (exposed for engine_run.cpp, unit tests,
// session_trading_day_open_ms, and session predicates).
// ---------------------------------------------------------------------------
// Pine time/date extraction from a Unix-ms bar timestamp in timezone `tz`.
// Value-identical to Pine hour()/minute()/dayofweek()/... (dayofweek 1=Sun..7=Sat,
// month 1..12, year full). Codegen routes hour()/minute()/... through these
// instead of an inline setenv+tzset lambda, which stops the per-call macOS
// tzset()->notifyd IPC storm: UTC uses tzset-free gmtime_r, other zones
// use the cached ScopedTimezone. DST-correct (localtime_r via the tz database).
int local_hour(int64_t bar_ms, const std::string& tz);
int local_minute(int64_t bar_ms, const std::string& tz);
int local_second(int64_t bar_ms, const std::string& tz);
int local_dayofmonth(int64_t bar_ms, const std::string& tz);
int local_dayofweek(int64_t bar_ms, const std::string& tz);
int local_month(int64_t bar_ms, const std::string& tz);
int local_year(int64_t bar_ms, const std::string& tz);
int local_weekofyear(int64_t bar_ms, const std::string& tz);
// The ISO 8601 week of a date, 1 to 53, from its year, day of the year and weekday:
// weeks begin on Monday, and the one that holds the year's first Thursday is week 1.
int iso_week_of_year(const std::tm& date);

// True when local_tm falls within any of the comma-separated HHMM-HHMM
// windows in windows_body.  "24x7" or empty always returns true.
bool local_time_in_session_windows(const std::string& windows_body,
                                   const struct tm& local_tm);

// True when the symbol's session trades at bar_ms: a window of it on one of
// its session days, where a session that names no days and has trading hours
// trades Monday to Friday (the weekday rule session_period_last_traded_close_ms
// reads), and 24x7 or an empty session every day. A run's listed holidays and
// dated hours count. The calendar a Pine time() reading a bar past its data steps.
bool session_trades_at(const std::string& session, const std::string& tz, int64_t bar_ms);

// True when bar_ms (Unix ms) falls inside the session string for the given tz.
bool passes_session_filter(const std::string& session,
                           const std::string& tz,
                           int64_t bar_ms);

// Floor bar_ms to local-calendar midnight in the given IANA timezone.
// DST edge-case: if mktime() fails for midnight (it returns -1 and sets
// errno), the implementation retries with midnight + 1 h and midnight + 2 h
// and uses the first that converts. A result of -1 with errno unset is a
// valid boundary (Unix second -1) and is kept. If no candidate converts,
// the run stops with the coded run failure engine_unclassified_error;
// nothing is printed to stderr. The offset used for midnight is the one
// at that local boundary, even if the exchange clock has changed by the
// time of the query.
int64_t calendar_day_open_local_ms(int64_t bar_ms, const std::string& tz);

// -------------------------------------------------------------------------
// time_tradingday built-in
// -------------------------------------------------------------------------
// Returns 00:00 UTC (Unix ms) of the date of the trading day that holds bar_ms, never the instant
// that day opens: its session day by the session's windows and day list (see the implementation).
int64_t session_trading_day_open_ms(int64_t bar_ms,
                                    const std::string& session,
                                    const std::string& tz);

// ---------------------------------------------------------------------------
// Session predicates backing session.is* Pine v6 variables.
//
// syminfo.session is the regular session: session.isfirstbar_regular /
// islastbar_regular mark its day, and session.isfirstbar / islastbar the
// chart's, which on an extended-hours chart takes in the pre- and post-market
// bars the chart holds (PineStrategyHost's session flags). A chart
// without extended hours holds none, so there each pair is one
// bar.
//
// The pre-market runs from where the market's extended hours begin on the bar's
// date to the day's first open, the post-market from its last close to where they
// end. Where no extended hours are given they are all of the date ahead of that open
// and behind that close. Windows count in any order; a break between them is neither,
// and an overnight or 24-hour session has neither.
// ---------------------------------------------------------------------------

bool session_in_market(const std::string& session,
                       const std::string& tz,
                       int64_t bar_ms);

bool session_in_premarket(const std::string& session,
                          const std::string& tz,
                          int64_t bar_ms);

bool session_in_postmarket(const std::string& session,
                           const std::string& tz,
                           int64_t bar_ms);

// Chart-timeframe forms: the rule the session.is* variables of a CHART bar
// follow. TradingView evaluates them on the chart bar, and a daily-or-higher
// bar covers whole session days rather than a time of day, so on "1D" and
// above it documents session.ismarket as always true and session.ispremarket
// / session.ispostmarket as always false (Pine docs, Sessions). OANDA:XAUUSD
// @1D made the gap physical: an 1800-1700 America/New_York session and a tape
// stamped at the 17:00 ET break put every daily open OUTSIDE the time-of-day
// windows above, session.ismarket never held, and a script that ANDs every
// signal with it took 0 trades against TradingView's 57. With an intraday or
// empty chart_tf these forms defer to the three-argument time-of-day forms
// above, byte for byte.
bool session_in_market(const std::string& session,
                       const std::string& tz,
                       int64_t bar_ms,
                       const std::string& chart_tf);

bool session_in_premarket(const std::string& session, const std::string& tz, int64_t bar_ms,
                          const std::string& chart_tf);
bool session_in_postmarket(const std::string& session, const std::string& tz, int64_t bar_ms,
                           const std::string& chart_tf);
// With the market's extended hours. With an empty text all of the bar's date ahead of its first open is pre-market,
// and all of it behind the last close post-market.
bool session_in_premarket(const std::string& session, const std::string& tz, int64_t bar_ms,
                          const std::string& chart_tf, const std::string& extended_hours);
bool session_in_postmarket(const std::string& session, const std::string& tz, int64_t bar_ms,
                           const std::string& chart_tf, const std::string& extended_hours);

// ---------------------------------------------------------------------------
// Deprecated `pine_*` spellings. They are exact inline forwards, kept so
// generated code and the source adapter compile unchanged; new code calls the
// neutral names above.
// ---------------------------------------------------------------------------

inline int64_t pine_time(int64_t bar_ms, const std::string& tf,
                         const std::string& session, const std::string& tz,
                         const std::string& chart_tf,
                         const std::string& syminfo_tz = std::string()) {
    return timeframe_time(bar_ms, tf, session, tz, chart_tf, syminfo_tz);
}

inline int64_t pine_time(int64_t bar_ms, const std::string& tf,
                         const std::string& session, const std::string& tz,
                         const std::string& chart_tf, const std::string& sym_tz,
                         const std::string& sym_session) {
    return timeframe_time(bar_ms, tf, session, tz, chart_tf, sym_tz, sym_session);
}

inline int64_t pine_time_close(int64_t bar_ms, const std::string& tf,
                               const std::string& session, const std::string& tz,
                               const std::string& chart_tf,
                               const std::string& syminfo_tz = std::string()) {
    return timeframe_time_close(bar_ms, tf, session, tz, chart_tf, syminfo_tz);
}

inline int64_t pine_time_close(int64_t bar_ms, const std::string& tf,
                               const std::string& session, const std::string& tz,
                               const std::string& chart_tf, const std::string& sym_tz,
                               const std::string& sym_session) {
    return timeframe_time_close(bar_ms, tf, session, tz, chart_tf, sym_tz, sym_session);
}

inline int pine_hour(int64_t bar_ms, const std::string& tz) { return local_hour(bar_ms, tz); }
inline int pine_minute(int64_t bar_ms, const std::string& tz) { return local_minute(bar_ms, tz); }
inline int pine_second(int64_t bar_ms, const std::string& tz) { return local_second(bar_ms, tz); }
inline int pine_dayofmonth(int64_t bar_ms, const std::string& tz) { return local_dayofmonth(bar_ms, tz); }
inline int pine_dayofweek(int64_t bar_ms, const std::string& tz) { return local_dayofweek(bar_ms, tz); }
inline int pine_month(int64_t bar_ms, const std::string& tz) { return local_month(bar_ms, tz); }
inline int pine_year(int64_t bar_ms, const std::string& tz) { return local_year(bar_ms, tz); }
inline int pine_weekofyear(int64_t bar_ms, const std::string& tz) { return local_weekofyear(bar_ms, tz); }

inline int64_t pine_time_tradingday(int64_t bar_ms, const std::string& session,
                                    const std::string& tz) {
    return session_trading_day_open_ms(bar_ms, session, tz);
}

inline bool pine_session_ismarket(const std::string& session, const std::string& tz,
                                  int64_t bar_ms) {
    return session_in_market(session, tz, bar_ms);
}

inline bool pine_session_ispremarket(const std::string& session, const std::string& tz,
                                     int64_t bar_ms) {
    return session_in_premarket(session, tz, bar_ms);
}

inline bool pine_session_ispostmarket(const std::string& session, const std::string& tz,
                                      int64_t bar_ms) {
    return session_in_postmarket(session, tz, bar_ms);
}

inline bool pine_session_ismarket(const std::string& session, const std::string& tz,
                                  int64_t bar_ms, const std::string& chart_tf) {
    return session_in_market(session, tz, bar_ms, chart_tf);
}

inline bool pine_session_ispremarket(const std::string& session, const std::string& tz,
                                     int64_t bar_ms, const std::string& chart_tf) {
    return session_in_premarket(session, tz, bar_ms, chart_tf);
}

inline bool pine_session_ispostmarket(const std::string& session, const std::string& tz,
                                      int64_t bar_ms, const std::string& chart_tf) {
    return session_in_postmarket(session, tz, bar_ms, chart_tf);
}

// ---------------------------------------------------------------------------
// TradingView's session clock across a daylight-saving switch (TradingView
// tapes of synthetic BINANCE:ETHUSDT.P 15 scripts,
// tests/fixtures/session_transition_clock). With an intraday `tf`,
// timeframe_time / timeframe_time_close read a session argument's occurrence
// that starts or ends at the switch's pre-transition wall time on the
// switch's date (New York 02:00 both ways, London 02:00 in autumn and 01:00
// in spring) on the post-transition offset throughout, and every other
// occurrence's repeated and skipped hour as TradingView does
// (session_argument_intraday_bar in src/session_time.cpp). The tapes pin a
// script's own session argument in New York and London; other zones follow
// the same form untaped.
// ---------------------------------------------------------------------------
namespace detail {
// The close of the intraday `tf` bar holding `bar_ms` on the SYMBOL's own
// session `session` in `tz`: the chart's time_close as the Pine host reads it
// on an intraday chart. On a day that the run lists it is the end by that day's
// hours (TradingCalendarScope::listed_close). Without hours it counts from midnight
// of `tz`, else it is timeframe_time_close's six-argument reading. One text of hours
// means the same hours, whoever gives it, so it follows the session clock above. No
// tape has a symbol session with an endpoint at its zone's switch hour yet.
int64_t symbol_session_time_close(int64_t bar_ms, const std::string& tf,
                                  const std::string& session, const std::string& tz,
                                  const std::string& chart_tf);
}  // namespace detail

} // namespace pineforge
