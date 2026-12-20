// The Pine adapter's quiet-bar gates move no value.
//
// Every TradingView policy hook the adapter runs at a bar boundary is now
// first asked whether its body has anything to act on, and is not run when
// it has not (src/source/pine_quiet_bar.hpp). Each precondition is the hook's
// own no-op condition, so a gated run must be the ungated run, value for
// value, at every point either can be observed. This TU is the witness,
// built three ways:
//
//   * test_adapter_quiet_bar, on the shipped library: check the reports,
//     margin calls and allocations. With the argument `transcript` it
//     prints the battery for test_adapter_quiet_bar_differential.
//   * test_adapter_quiet_bar_ungated, on the source layer compiled with
//     PINEFORGE_PINE_QUIET_BAR_GATES=0: the same transcript without a gate.
//     The differential row requires the two transcripts to be identical.
//   * test_adapter_quiet_bar_probe, on the source layer compiled with the
//     probe: inspect order tickets, fills and balances on flat and held bars.
//
// The battery: fixture scenarios aimed at each gated hook -- nothing live,
// held positions at full margin and leveraged, resting and re-issued
// brackets, trailing exits, parents pending with their legs staged, flat
// stop pairs, same-bar batches, pyramiding market adds behind a gapped
// bracket, declined reversals, margin calls, calc_on_order_fills,
// process_orders_on_close, an intraday loss rule, account FX, a stream --
// and seeded random strategies over random configurations and tapes. Each
// runs with the magnifier off and on and with broker-state hash recording
// on and off. A run's observations: the source layer's fold
// (hash_host_extension) and the physical book at every source callback, every
// recorded broker-state hash row, the final broker-state hash and every
// closed trade row.
//
// Keep random draws in separate statements. Argument evaluation order
// varies by compiler and must not select a different tape.
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>
#if defined(PINEFORGE_QUIET_BAR_WITNESS_PROBE)
#include "order_link_replay.hpp"
#endif
// Counts the quiet bars' heap allocations: every replaceable form, one
// allocator. `allocations` below reads its count; `count_allocations` says
// whether a bar records it.
#include "global_allocation_replacement.hpp"
#include "equity_stats_reference.hpp"
#include "report_failure_checks.hpp"

#include <algorithm>
#include <cinttypes>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iterator>
#include <limits>
#include <new>
#include <stdexcept>
#include <map>
#include <string>
#include <vector>

namespace {
bool count_allocations = false;
std::size_t& allocations = global_allocation::allocations;
}  // namespace

namespace {
using namespace pineforge;

int failures = 0;
int checks = 0;
#define CHECK(condition) do {                                                  \
    ++checks;                                                                  \
    if (!(condition)) {                                                        \
        std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #condition); \
        ++failures;                                                            \
    }                                                                          \
} while (0)

constexpr std::uint64_t kProbeExecutionHash = 0x5eed1234abcd0014ull;
constexpr std::int64_t T = 1736121600000LL;
constexpr double kNa = std::numeric_limits<double>::quiet_NaN();

// ── Tapes ───────────────────────────────────────────────────────────────
Bar mk(int index, double o, double h, double l, double c) {
    return {o, h, l, c, 1.0, T + static_cast<std::int64_t>(index) * 60000};
}

// A triangular wave in quarter steps: every price on the 0.25 tick.
std::vector<Bar> wave(int count, double base = 100.0) {
    std::vector<Bar> bars;
    for (int i = 0; i < count; ++i) {
        const int phase = i % 8;
        const int triangle = phase < 4 ? phase : 8 - phase;
        const double p = base + 0.5 * triangle + 0.25 * (i % 3);
        bars.push_back(mk(i, p, p + 0.5, p - 0.5, p + 0.25));
    }
    return bars;
}

// A steady climb, then a fall: the trailing exits' tape.
std::vector<Bar> ramp(int count) {
    std::vector<Bar> bars;
    for (int i = 0; i < count; ++i) {
        const double p = i < count / 2 ? 100.0 + 0.5 * i : 100.0 + 0.5 * (count - i);
        bars.push_back(mk(i, p, p + 0.75, p - 0.25, p + 0.5));
    }
    return bars;
}

// Splice explicit bars into a tape at their indices (timestamps restamped).
std::vector<Bar> with(std::vector<Bar> bars, const std::vector<Bar>& spliced) {
    for (const Bar& bar : spliced) {
        const auto index = static_cast<std::size_t>((bar.timestamp - T) / 60000);
        if (index < bars.size()) bars[index] = bar;
    }
    return bars;
}

class QuietHost;
using Script = std::function<void(QuietHost&, int, const Bar&)>;

struct Setup {
    source::PineStrategyConfig config{};
    double mintick = 0.25;
    double qty_step = 0.0;
    double intraday_loss = 0.0;
    bool fx_series = false;
    int intraday_cap = 0;             // max_intraday_filled_orders
    bool cap_defers_close = false;    // intraday_cap_defer_pooc_close
    int trail_ticks = 0;              // shortest start distance the script can request
    int trail_choices = 1;            // consecutive tick distances, starting there
};

struct Scenario {
    std::string name;
    Setup setup;
    std::vector<Bar> bars;
    Script script;
    int stream_warmup = 0;  // > 0: stream_begin these bars, push the rest
};

// A fill's time includes the leg it traded on. A sale on the way to the
// high leaves the book before the look there. A sale sent at the close
// comes after the first look there.
struct Booking {
    int bar;
    NativePathPhase leg;
    double price;
    double units;  // buys positive, sales negative
    double charge;
    std::uint64_t lot;  // pairs a cut with its opening fill, even on a tie
    double path_price;  // before slippage
    NativePriceProvenance origin = NativePriceProvenance::Confirmed;
};

// Hold integer counts so a sequence of partial sales can exhaust a lot
// exactly. A cut transfers the part of the paid fee no longer held.
constexpr double unit = 1e-8;
double rounded_charge(double amount) {
    if (!(amount > 0.0)) return amount;
    double scale = 1;
    while (amount * scale < 1e9) scale *= 10;
    const double whole = std::floor(amount * scale);
    return (whole + (amount >= (whole + 0.5) / scale)) / scale;
}

struct Holding {
    Booking entry;
    std::int64_t remaining;

    double paid() const {
        if (!remaining || !entry.charge) return 0.0;
        const auto original = std::llround(entry.units / unit);
        if (remaining == original) return entry.charge;
        return rounded_charge((static_cast<double>(remaining) / original) * entry.charge);
    }
};

struct Position {
    std::vector<Holding> lots;
    double wins = 0, losses = 0;
    double outstanding = 0, size = 0, average = 0;

    double profit(double price, double rate) const {
        return (price - average) * size * rate + 0.0;
    }

    void book(const Booking& fill, double rate) {
        const auto quantity = std::llround(fill.units / unit);
        if (lots.empty() || (size > 0) == (quantity > 0)) {
            lots.push_back({fill, quantity});
        } else {
            auto lot = std::find_if(lots.begin(), lots.end(), [&](const Holding& h) {
                return h.entry.lot == fill.lot;
            });
            if (lot == lots.end() || std::abs(quantity) > std::abs(lot->remaining))
                throw std::logic_error("cut counts=" + std::to_string(std::abs(quantity)) +
                    " held=" + std::to_string(lot == lots.end() ? 0 : std::abs(lot->remaining)));
            const double before = lot->paid();
            lot->remaining += quantity;
            const double gross = (lot->entry.price - fill.price) * fill.units * rate;
            const double result = gross - (before - lot->paid()) - fill.charge;
            if (result > 0) wins += result;
            else losses -= result;
            if (!lot->remaining) lots.erase(lot);
        }
        std::int64_t count = 0;
        double cost = 0;
        outstanding = 0;
        for (const auto& lot : lots) {
            cost += (std::abs(lot.remaining) * unit) * lot.entry.price;
            count += lot.remaining;
            outstanding += lot.paid();
        }
        size = count * unit;
        average = size ? cost / std::abs(size) : 0.0;
    }
};

struct AccountWalk {
    explicit AccountWalk(double capital) : low(capital), peak(capital) {}

    pf_equity_stats_t stats{};
    double low, peak;

    void compare(double high, double deep, double other_peak) {
        const double rise = high - low, drop = peak - deep;
        stats.max_equity_runup = std::max(stats.max_equity_runup, rise);
        stats.max_equity_drawdown = std::max(stats.max_equity_drawdown, drop);
        if (high > 0)
            stats.max_equity_runup_pct = std::max(stats.max_equity_runup_pct, rise / high * 100.0);
        // Below zero the smaller peak gives the larger percentage.
        const double base = deep < 0 ? other_peak : peak;
        if (base > 0)
            stats.max_equity_drawdown_pct = std::max(stats.max_equity_drawdown_pct, (base - deep) / base * 100.0);
    }

    // A lot can move both bounds. At a halt only a gain can lower
    // the floor and only a loss can raise the peak.
    void booked(double closed, double open, double other_peak) {
        const double high = closed + std::max(open, 0.0);
        const double deep = closed + std::min(open, 0.0);
        low = std::min(low, high);
        peak = std::max(peak, deep);
        compare(high, deep, other_peak);
    }

    void look(double closed, double open, double other_peak) {
        const double equity = closed + open;
        if (open > 0) low = std::min(low, equity);
        if (open < 0) peak = std::max(peak, equity);
        compare(equity, equity, other_peak);
    }
};

constexpr std::int64_t fx_times[] = {T, T + 20 * 60000, T + 40 * 60000};
constexpr double fx_rates[] = {1.0, 1.25, 0.75};

double rate_at(const Setup& setup, const Bar& bar) {
    if (!setup.fx_series) return 1.0;
    const auto end = std::upper_bound(std::begin(fx_times), std::end(fx_times), bar.timestamp);
    return end == fx_times ? 1.0 : fx_rates[end - fx_times - 1];
}

// One point is worth one unit of quote currency on these tapes. Buy
// whole steps once, at the first fill's exchange rate, and keep the change.
void buy_and_hold(pf_equity_stats_t& e, const Setup& setup, const std::vector<Bar>& bars,
                  const std::vector<Booking>& fills) {
    const double capital = setup.config.initial_capital;
    const double start = fills.empty() ? bars.front().open : fills.front().price;
    const double finish = bars.back().close;
    e.buy_hold_return = e.buy_hold_return_pct = kNa;
    if (!(start > 0) || !std::isfinite(start) || !std::isfinite(finish)) return;
    if (fills.empty()) {
        const double change = finish / start - 1.0;
        e.buy_hold_return = capital * change;
        e.buy_hold_return_pct = change * 100.0;
        return;
    }
    const double rate = rate_at(setup, bars[fills.front().bar]);
    const auto step = setup.qty_step > 0 ? std::llround(setup.qty_step / unit) : 1LL;
    const auto affordable = static_cast<std::int64_t>(std::max(0.0, capital) * 1e8 / (start * rate));
    const double units = (affordable / step * step) * unit;
    e.buy_hold_return = (finish - start) * units * rate + 0.0;
    if (capital > 0) e.buy_hold_return_pct = e.buy_hold_return / capital * 100.0;
}

void annualize(pf_equity_stats_t& e, double capital, double final_equity,
               double net, double span_ms) {
    e.cagr = e.calmar = e.recovery_factor = kNa;
    if (span_ms > 0 && capital > 0 && final_equity > 0) {
        const double years = span_ms / (365.25 * 86400000.0);
        const double ratio = final_equity / capital;
        if (span_ms >= 86400000.0)
            e.cagr = (std::pow(ratio, 1.0 / years) - 1.0) * 100.0;
        if (!std::isfinite(e.cagr))
            e.cagr = (ratio - 1.0) * (1.0 / years) * 100.0;
    }
    if (e.max_equity_drawdown > 0) e.recovery_factor = net / e.max_equity_drawdown;
    if (e.max_equity_drawdown_pct > 0 && !std::isnan(e.cagr))
        e.calmar = e.cagr / e.max_equity_drawdown_pct;
}

// Extra looks can only lower the low or raise the peak. Keep the marks
// required by the tape and, separately, every possible extra look. A
// field common to both follows without knowing which trails were live.
struct Reference {
    pf_equity_stats_t required;
    pf_equity_stats_t possible;
};

Reference reference_equity(const Setup& setup, const std::vector<Bar>& bars,
                           const std::vector<Booking>& fills) {
    const double capital = setup.config.initial_capital;
    AccountWalk walk(capital), possible(capital);
    auto& e = walk.stats;
    Position position;
    const auto settled = [&] { return capital + (position.wins - position.losses); };
    const auto closed = [&] { return settled() - position.outstanding; };
    int occupied = 0;
    std::vector<double> returns, month_ends;
    double previous = 0;
    auto next = fills.begin();
    for (int i = 0; i < static_cast<int>(bars.size()); ++i) {
        const Bar& bar = bars[i];
        const double rate = rate_at(setup, bar);
        const auto profit = [&](double price) { return position.profit(price, rate); };
        const auto extra_look = [&](double price) {
            possible.look(closed(), profit(price), walk.peak);
        };
        const auto look = [&](double price) {
            walk.look(closed(), profit(price), possible.peak);
            extra_look(price);
        };
        double mark = bar.close;
        using Phase = NativePathPhase;
        const auto tick = [&](double price) { return std::llround(price / setup.mintick); };
        auto here = tick(bar.open);
        const auto extra_starts = [&](std::int64_t end) {
            if (setup.trail_ticks && !position.lots.empty()) {
                while (here != end) {
                    here += here < end ? 1 : -1;
                    for (const auto& lot : position.lots) {
                        const auto distance = (here - tick(lot.entry.price)) * (lot.remaining > 0 ? 1 : -1);
                        if (distance >= setup.trail_ticks && distance < setup.trail_ticks + setup.trail_choices) {
                            extra_look(here * setup.mintick);
                            break;
                        }
                    }
                }
            }
            here = end;
        };
        const auto trade = [&] {
            mark = next->price;
            position.book(*next++, rate);
            walk.booked(closed(), profit(mark), possible.peak);
            possible.booked(closed(), profit(mark), walk.peak);
        };
        const auto here_on = [&](Phase leg) {
            return next != fills.end() && next->bar == i && next->leg == leg;
        };
        const auto halt = [&](Phase leg, double price) {
            const auto end = tick(price);
            const auto first = next;
            // The first round must precede the look. A reply at the
            // same price can follow it without a different leg stamp.
            auto last_first_round = next;
            while (here_on(leg)) {
                const auto at = tick(next->path_price);
                extra_starts(at);
                if (at == end && leg != Phase::Close) {
                    const double margin = position.size > 0 ? setup.config.margin_long
                                                            : setup.config.margin_short;
                    const double required = rounded_charge(std::abs(position.size) * price * rate
                        * (std::isfinite(margin) ? margin / 100.0 : 1.0));
                    const double equity = settled() + (profit(price) - position.outstanding);
                    if (next != first || (leg != Phase::Open && setup.config.calc_on_order_fills) ||
                        required > equity || (setup.intraday_loss > 0 && capital - equity >= setup.intraday_loss))
                        extra_look(price);
                    else last_first_round = next + 1;
                }
                trade();
            }
            extra_starts(end);
            // An unslipped last booking already includes the same equity
            // on both sides of the comparison, even if it was a reply.
            if (first == next || next == last_first_round || leg == Phase::Close ||
                (next - 1)->path_price != price || (next - 1)->price == price)
                look(price);
            else extra_look(price);
        };
        halt(Phase::Open, bar.open);
        if (bar.open - bar.low <= bar.high - bar.open) {
            halt(Phase::Low, bar.low);
            halt(Phase::High, bar.high);
        } else {
            halt(Phase::High, bar.high);
            halt(Phase::Low, bar.low);
        }
        halt(Phase::Close, bar.close);
        while (here_on(Phase::None) && (!setup.config.process_orders_on_close ||
               next->origin == NativePriceProvenance::CurrentExecution))
            trade();
        look(bar.close);
        if (setup.config.process_orders_on_close) {
            while (here_on(Phase::None)) {
                trade();
                if (here_on(Phase::None)) extra_look(bar.close);
            }
            look(bar.close);
        }

        // The point keeps the last booked price. The final mark always
        // uses the close, even on a bar with a fill.
        if (!position.lots.empty()) ++occupied;
        const double point = settled() + (profit(mark) - position.outstanding);
        if (i && previous > 0) returns.push_back(point / previous - 1.0);
        previous = point;
        if (i + 1 == static_cast<int>(bars.size()) ||
            equity_stats_reference::month_key_utc(bar.timestamp) !=
                equity_stats_reference::month_key_utc(bars[i + 1].timestamp))
            month_ends.push_back(point);
        e.open_pl = profit(bar.close);
    }
    if (next != fills.end())
        throw std::logic_error("fill timing: consumed=" + std::to_string(next - fills.begin())
                             + " recorded=" + std::to_string(fills.size()));
    const double span = static_cast<double>(bars.back().timestamp - bars.front().timestamp);
    e.time_in_market_pct = static_cast<double>(occupied) / bars.size() * 100.0;
    const double density = (bars.size() - 1) / (span / (365.25 * 86400000.0));
    equity_stats_reference::sharpe_sortino(returns, 0.02 / density, std::sqrt(density),
                                           &e.sharpe_bar, &e.sortino_bar);
    returns.clear();
    for (std::size_t i = 1; i < month_ends.size(); ++i)
        if (month_ends[i - 1] > 0) returns.push_back(month_ends[i] / month_ends[i - 1] - 1.0);
    equity_stats_reference::sharpe_sortino(returns, 0.02 / 12.0, std::sqrt(12.0),
                                           &e.sharpe_monthly, &e.sortino_monthly);
    const double final_equity = settled() + (e.open_pl - position.outstanding);
    const double net = position.wins - position.losses - position.outstanding;
    annualize(e, capital, final_equity, net, span);
    buy_and_hold(e, setup, bars, fills);
    annualize(possible.stats, capital, final_equity, net, span);
    return {e, possible.stats};
}

source::PineStrategyConfig base_config() {
    source::PineStrategyConfig config;
    config.initial_capital = 10000.0;
    config.default_qty_type = static_cast<int>(QtyType::FIXED);
    config.default_qty_value = 2.0;
    config.pyramiding = 1;
    config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
    config.commission_value = 0.0;
    return config;
}

void check_value(const std::string& scenario, const char* field, double actual, double expected) {
    ++checks;
    if (std::memcmp(&actual, &expected, sizeof(double)) == 0) return;
    std::fprintf(stderr, "FAIL %s %s actual=%.17g expected=%.17g\n",
                 scenario.c_str(), field, actual, expected);
    ++failures;
}

void check_hand_walks() {
    Setup setup{base_config()};
    setup.config.initial_capital = 1000;
    setup.config.commission_value = 1;
    const auto buy = mk(0, 100, 100, 100, 100);
    const auto rise = mk(1, 105, 105, 105, 105);
    const auto sale = mk(2, 105, 105, 105, 105);
    const Booking entry{0, NativePathPhase::Open, 100, 1, 1, 1, 100};
    // Buying leaves 999. Selling before the look leaves 999 + 5 - 1
    // = 1003. Holding through it first reaches 1004 without the sale fee.
    const auto waiting = reference_equity(setup, {buy, rise},
        {entry, {1, NativePathPhase::Open, 105, -1, 1, 1, 105}}).required;
    check_value("WaitingSale", "max_equity_drawdown", waiting.max_equity_drawdown, 1);
    check_value("WaitingSale", "max_equity_drawdown_pct", waiting.max_equity_drawdown_pct, 0.1);
    check_value("WaitingSale", "max_equity_runup", waiting.max_equity_runup, 4);
    check_value("WaitingSale", "max_equity_runup_pct", waiting.max_equity_runup_pct, 4.0 / 1003 * 100);
    check_value("WaitingSale", "recovery_factor", waiting.recovery_factor, 3);
    const auto held = reference_equity(setup, {buy, rise, sale},
        {entry, {2, NativePathPhase::Open, 105, -1, 1, 1, 105}}).required;
    check_value("HeldOverHalt", "max_equity_drawdown", held.max_equity_drawdown, 1);
    check_value("HeldOverHalt", "max_equity_runup", held.max_equity_runup, 5);
    check_value("HeldOverHalt", "max_equity_runup_pct", held.max_equity_runup_pct, 5.0 / 1004 * 100);
    check_value("HeldOverHalt", "open_pl", held.open_pl, 0);
}

struct RecordedRowFields {
    int bar;
    std::int64_t time;
    double mark;
    NativePhysicalPosition position;
    int pending;
    std::size_t closed;
};

// A generated-strategy-shaped source host whose body is the scenario's
// script. It observes the source layer at every callback it is given.
class QuietHost final : public source::PineStrategyHost {
public:
    QuietHost(const Scenario& scenario, bool portable, bool recording)
        : script_(scenario.script), portable_(portable) {
        attach_pine_execution_adapter();
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(scenario.setup.mintick);
        if (scenario.setup.qty_step > 0.0)
            set_syminfo_metadata("qty_step", scenario.setup.qty_step);
        configure_pine_strategy(scenario.setup.config);
        if (scenario.setup.intraday_loss > 0.0)
            set_pine_risk_max_intraday_loss(scenario.setup.intraday_loss, false);
        if (scenario.setup.intraday_cap > 0)
            set_pine_risk_max_intraday_filled_orders(scenario.setup.intraday_cap);
        if (scenario.setup.cap_defers_close)
            set_syminfo_metadata("intraday_cap_defer_pooc_close", 1.0);
        if (scenario.setup.fx_series) {
            set_account_currency_fx_series(fx_times, fx_rates, 3);
        }
        set_broker_state_hash_recording(recording);
    }

    std::uint64_t broker_state_hash_projection() const override {
        if (portable_) return broker_state_hash_from_execution_hash(kProbeExecutionHash);
        const auto hash = source::PineStrategyHost::broker_state_hash_projection();
        if (transcript_rows) {
            finish_transcript_row();
            projected_ = {pine_bar_index(), current_bar_.timestamp, current_bar_.close,
                          physical_position(), pending_order_count(), rows().size()};
        }
        return hash;
    }

    // The broker appends or refreshes its last row *after* the projection
    // returns. Its retained count at the next projection identifies that row.
    void finish_transcript_row() const {
        if (recorded_hashes().size() > transcript_rows->size())
            transcript_rows->push_back(projected_);
        else if (!transcript_rows->empty())
            transcript_rows->back() = projected_;
    }

    std::vector<RecordedRowFields>* transcript_rows = nullptr;

#if defined(PINEFORGE_QUIET_BAR_WITNESS_PROBE)
    const auto& machine_state() const {
        return source::OrderLinkTest::active(link_).machine.state();
    }
    std::uint64_t fills = 0;
#endif

    // A waiting order keeps its side: a call for the other side under its id
    // stops the run (RE10028). Cancel the id before such a call.
    void turn_id(const std::string& id, bool is_long) {
        const auto [last, first_call] = sides_.try_emplace(id, is_long);
        if (first_call || last->second == is_long) return;
        strategy_cancel(id);
        last->second = is_long;
    }

    // Each execution supplies its cuts in booking order, then any new
    // lot. Copy only fill facts here, before the report is assembled.
    std::vector<Booking> bookings;
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
#if defined(PINEFORGE_QUIET_BAR_WITNESS_PROBE)
        ++fills;
#endif
        const auto& time = event.cursor.point;
        const auto leg = time.provenance == NativePriceProvenance::AfterCalculationClose
            ? NativePathPhase::None : time.path_phase;
        for (std::size_t j = 0; j < event.closed_trade_count; ++j) {
            const auto cut = trades_.numeric_at(event.first_trade_index + j);
            bookings.push_back({time.interval_index, leg, event.resolved_price,
                                cut.is_long ? -cut.qty : cut.qty, cut.exit_commission,
                                cut.entry_incarnation, event.raw_price, time.provenance});
        }
        if (event.opened_units != 0) {
            bookings.push_back({time.interval_index, leg, event.resolved_price, event.opened_units,
                                pyramid_entries_.back().entry_commission_account,
                                event.opened_lot_incarnation, event.raw_price, time.provenance});
        }
    }

    void on_source_bar(const Bar& bar) override {
        if (count_allocations) {
            quiet_allocations.push_back(allocations - allocation_mark_);
        }
        boundary.push_back(fold());
        const int index = pine_bar_index();
        repeat_ = index == last_index_ ? repeat_ + 1 : 0;
        last_index_ = index;
        script_(*this, index, bar);
        allocation_mark_ = allocations;
    }

    // How many callbacks of this bar came before this one: fill
    // recalculations re-enter the script on the bar it already evaluated.
    int repeat() const noexcept { return repeat_; }

    // The source layer (host extension, adapter, scheduler) and the book.
    std::uint64_t fold() const {
        BrokerStateHashSink f;
        hash_host_extension(f);
        const auto book = physical_position();
        f.d(book.signed_units);
        f.d(book.average_price);
        f.u(book.lot_count);
        f.i(pending_order_count());
        return f.h;
    }

    std::uint64_t continuation() {
        return execution_consumer().continuation_hash();
    }

    const TradeLedger& rows() const { return trades_; }
    const std::vector<std::uint64_t>& recorded_hashes() const { return broker_state_hashes_; }
    std::vector<std::uint64_t> boundary;
    std::vector<std::size_t> quiet_allocations;

private:
    mutable RecordedRowFields projected_{};
    Script script_;
    bool portable_;
    std::map<std::string, bool> sides_;  // the side of each id's last entry or plain order
    std::size_t allocation_mark_ = 0;
    int last_index_ = -1;
    int repeat_ = 0;
};

// ── Fixture scenarios, one or more per gated hook ───────────────────────
Scenario scenario(std::string name, Setup setup, std::vector<Bar> bars, Script script) {
    return Scenario{std::move(name), std::move(setup), std::move(bars), std::move(script)};
}

std::vector<Scenario> fixtures() {
    std::vector<Scenario> out;

    // Nothing live at any bar: every gate quiet (the cost row's run).
    out.push_back(scenario("Quiet", Setup{base_config()}, wave(40),
                           [](QuietHost&, int, const Bar&) {}));

    // A long held at full margin with a lot grid: the one-contract money
    // call and its trail twin are consulted every bar the long is held.
    {
        Setup setup{base_config()};
        setup.qty_step = 0.25;
        setup.config.default_qty_value = 90.0;
        out.push_back(scenario("HoldLongFull", setup, wave(40),
            [](QuietHost& h, int i, const Bar&) {
                if (i == 2) h.strategy_entry("L", true);
                if (i == 30) h.strategy_close("L");
            }));
    }

    // A leveraged short that a spike margin-calls, its bracket revived by
    // the call; a leveraged long that a slump margin-calls.
    {
        Setup setup{base_config()};
        setup.mintick = 0.01;
        setup.config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        setup.config.default_qty_value = 100.0;
        setup.config.margin_short = 20.0;
        setup.config.margin_long = 25.0;
        auto bars = wave(36, 90.0);
        bars = with(bars, {mk(0, 100, 100, 100, 100), mk(1, 100, 101, 90, 90),
                           mk(2, 91, 91, 91, 91), mk(3, 165, 170, 160, 168),
                           mk(4, 175, 185, 170, 180), mk(5, 170, 171, 169, 170),
                           mk(20, 100, 100, 99, 100), mk(21, 100, 100, 99, 99),
                           mk(22, 80, 81, 60, 62), mk(23, 62, 63, 61, 62)});
        out.push_back(scenario("MarginCalls", setup, bars,
            [](QuietHost& h, int i, const Bar&) {
                if (i == 0) {
                    h.strategy_entry("S", false);
                    h.strategy_exit("XS", "S", kNa, 180.0, kNa, kNa, kNa, 100.0, "");
                }
                if (i == 10) h.strategy_close("S");
                if (i == 18) h.strategy_entry("L", true);
                if (i == 30) h.strategy_close_all();
            }));
    }

    // The corpus has no margin-call regime, so this is the witness's own:
    // over-sized fixed-quantity positions at 25 % (long) and 20 % (short)
    // margin, three cycles each, every one margin-called by a slump or a
    // spike -- one short under a far bracket that the call revives -- while
    // the calls' checkpoints consult the book bar after bar.
    {
        Setup setup{base_config()};
        setup.config.default_qty_value = 300.0;
        setup.config.pyramiding = 1;
        setup.config.margin_long = 25.0;
        setup.config.margin_short = 20.0;
        std::vector<Bar> shocks;
        for (int cycle = 0; cycle < 3; ++cycle) {
            const int at = 20 * cycle;
            shocks.push_back(mk(at + 5, 100.5, 118, 100, 116));
            shocks.push_back(mk(at + 6, 116, 117, 108, 110));
            shocks.push_back(mk(at + 15, 99.5, 100, 78, 80));
            shocks.push_back(mk(at + 16, 80, 90, 79, 88));
        }
        out.push_back(scenario("MarginCallCycles", setup, with(wave(64), shocks),
            [](QuietHost& h, int i, const Bar& bar) {
                const int phase = i % 20;
                if (phase == 2) {
                    h.strategy_entry("S", false);
                    if (i == 22) h.strategy_exit("sx", "S", kNa, bar.close + 30.0);
                }
                if (phase == 9 || phase == 19) h.strategy_close_all();
                if (phase == 12) h.strategy_entry("L", true);
            }));
    }

    // One entry slot: buy 200 at 100, then two opening gaps (rule 21).
    // At 98: equity = 10,000 - 200 * 2 = 9,600, required = 200 * 49 = 9,800.
    // Sell 4 * floor(200 / 49) = 16; 184 * 49 = 9,016 fits. Realized loss = 32.
    // At 90: equity = 10,000 - 32 - 184 * 10 = 8,128, required = 184 * 45 = 8,280.
    // Sell 4 * floor(152 / 45) = 12; 172 * 45 = 7,740 fits.
    {
        Setup setup{base_config()};
        setup.qty_step = 1.0;
        setup.config.default_qty_value = 200.0;
        setup.config.margin_long = 50.0;
        out.push_back(scenario("TwoMarginGaps", setup,
            {mk(0, 100, 100, 100, 100), mk(1, 100, 100, 100, 100),
             mk(2, 98, 98, 98, 98), mk(3, 90, 90, 90, 90)},
            [](QuietHost& h, int, const Bar&) { h.strategy_entry("L", true); }));
    }

    // A bracket resting under a held long for many bars, re-issued every
    // bar, until a leg fills; then a second one that rests to the end.
    out.push_back(scenario("Bracket", Setup{base_config()}, wave(48),
        [](QuietHost& h, int i, const Bar& bar) {
            if (i == 1 || i == 30) h.strategy_entry("B", true);
            if (i >= 1 && i < 20)
                h.strategy_exit("tp", "B", bar.close + 6.0, bar.close - 6.0);
            if (i == 20) h.strategy_exit("tp", "B", bar.close + 0.5, bar.close - 0.5);
            if (i == 30) h.strategy_exit("tp2", "B", bar.close + 9.0, bar.close - 9.0);
        }));

    // A trailing exit that arms on the climb and fills on the fall.
    {
        Setup setup{base_config()};
        setup.trail_ticks = 8;
        out.push_back(scenario("Trail", setup, ramp(48),
            [ticks = setup.trail_ticks](QuietHost& h, int i, const Bar&) {
                if (i == 1) {
                    h.strategy_entry("T", true);
                    h.strategy_exit("tr", "T", kNa, kNa, ticks, 4.0);
                }
            }));
    }

    // Opposite stops rest until a gap reaches the buy at the open and
    // the falling leg reaches the sell.
    {
        Setup setup{base_config()};
        setup.config.pyramiding = 2;
        auto bars = with(wave(40), {mk(24, 110, 111, 89, 100)});
        out.push_back(scenario("DualStops", setup, bars,
            [](QuietHost& h, int i, const Bar&) {
                if (i == 2) {
                    h.strategy_entry("up", true, kNa, 105.0);
                    h.strategy_entry("dn", false, kNa, 95.0);
                }
                if (i == 34) h.strategy_close_all();
            }));
    }

    // Both stops are through at the next open. The buy trades first
    // even though the sell was called first.
    {
        Setup setup{base_config()};
        setup.config.pyramiding = 2;
        out.push_back(scenario("InvertedStops", setup, wave(40),
            [](QuietHost& h, int i, const Bar& bar) {
                const int phase = i % 10;
                if (phase == 2) {
                    h.strategy_entry("dn", false, kNa, bar.close + 1.0);
                    h.strategy_entry("up", true, kNa, bar.close - 1.0);
                }
                if (phase == 7) {
                    h.strategy_cancel_all();
                    h.strategy_close_all();
                }
            }));
    }

    // A takes the only slot at its call. Stopping A out before the bar
    // reaches B's level cannot revive the refused call. Keep the witness key.
    out.push_back(scenario("ThrottledStopEntry", Setup{base_config()},
        with(wave(40), {mk(11, 101, 104, 98, 103)}),
        [](QuietHost& h, int i, const Bar&) {
            if (i == 10) {
                h.strategy_entry("A", true);
                h.strategy_exit("XA", "A", kNa, 99.5);
                h.strategy_entry("B", true, kNa, 103.5);
            }
            if (i == 20) {
                h.strategy_cancel_all();
                h.strategy_close_all();
            }
        }));

    // A parent limit pending below the price with its bracket staged
    // behind it, filled many bars later.
    out.push_back(scenario("PendingParent", Setup{base_config()},
        with(wave(40), {mk(20, 100, 100.5, 97, 99)}),
        [](QuietHost& h, int i, const Bar&) {
            if (i == 2) {
                h.strategy_entry("P", true, 97.5);
                h.strategy_exit("px", "P", 103.0, 94.0);
            }
        }));

    // Pyramided market adds behind a from_entry stop the next open gaps
    // through (the gapped bracket re-accepted behind the add).
    {
        Setup setup{base_config()};
        setup.config.pyramiding = 3;
        auto bars = with(wave(40), {mk(13, 97, 98, 96, 97)});
        out.push_back(scenario("GappedAdd", setup, bars,
            [](QuietHost& h, int i, const Bar&) {
                if (i == 2) {
                    h.strategy_entry("L", true);
                    h.strategy_exit("X", "L", kNa, 98.5);
                }
                if (i == 12) h.strategy_entry("L", true);
                if (i == 30) h.strategy_close_all();
            }));
    }

    // A reversal that cannot be afforded at the next open while its
    // position's bracket is touched on the same bar; re-issued later.
    {
        Setup setup{base_config()};
        setup.mintick = 0.01;
        setup.config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        setup.config.default_qty_value = 100.0;
        auto bars = with(wave(24, 95.0), {
            mk(0, 100, 100, 100, 100), mk(1, 100, 112, 99, 110),
            mk(2, 111, 112, 89, 111), mk(3, 111, 112, 88, 111),
            mk(4, 110, 110, 110, 110), mk(5, 110, 110, 110, 110),
            mk(6, 96, 97, 89, 95), mk(7, 95, 95, 95, 95)});
        out.push_back(scenario("DeclinedReversal", setup, bars,
            [](QuietHost& h, int i, const Bar&) {
                if (i == 0) h.strategy_entry("L", true);
                if (i == 1) {
                    h.strategy_exit("X", "L", kNa, 90.0, kNa, kNa, kNa, 100.0, "");
                    h.strategy_entry("S", false);
                }
                if (i == 5) h.strategy_exit("X", "L", kNa, 95.0, kNa, kNa, kNa, 100.0, "");
            }));
    }

    // calc_on_order_fills: fills recalculate the script, which re-prices
    // exits and stages requests for the next open.
    {
        Setup setup{base_config()};
        setup.config.calc_on_order_fills = true;
        setup.config.pyramiding = 2;
        out.push_back(scenario("CalcOnFills", setup, wave(40),
            [](QuietHost& h, int i, const Bar& bar) {
                const int phase = i % 10;
                if (phase == 1) h.strategy_entry("C", true);
                if (phase >= 1 && phase < 8)
                    h.strategy_exit("cx", "C", bar.close + 1.0, bar.close - 1.25);
                if (phase == 4) h.strategy_entry("D", true, kNa, bar.close + 0.25);
                if (phase == 8) h.strategy_close_all();
            }));
    }

    // process_orders_on_close with explicit opposite entries at pyramiding
    // 0 (the terminal gross pair), limit entries marketable at the close,
    // same-bar exits and a carried short.
    {
        Setup setup{base_config()};
        setup.config.process_orders_on_close = true;
        setup.config.pyramiding = 0;
        setup.qty_step = 0.25;
        out.push_back(scenario("CloseOrders", setup, wave(48),
            [](QuietHost& h, int i, const Bar& bar) {
                const int phase = i % 12;
                if (phase == 1) {
                    h.strategy_entry("A", true, kNa, kNa, 2.0);
                    h.strategy_entry("B", false, kNa, kNa, 3.0);
                }
                if (phase == 3) h.strategy_entry("A", true, bar.close + 0.25, kNa, 2.0);
                if (phase >= 3 && phase < 7)
                    h.strategy_exit("ax", "A", bar.close + 0.75, bar.close - 0.25);
                if (phase == 8) h.strategy_entry("S", false, kNa, kNa, 2.0);
                if (phase == 11) h.strategy_close_all();
            }));
    }

    // process_orders_on_close with slippage and a lot grid: the slipped
    // opening money scope and the rounded short checkpoint consult their
    // books.
    {
        Setup setup{base_config()};
        setup.config.process_orders_on_close = true;
        setup.config.slippage = 1;
        setup.qty_step = 0.25;
        out.push_back(scenario("CloseOrdersSlipped", setup, wave(36),
            [](QuietHost& h, int i, const Bar&) {
                if (i == 2) h.strategy_entry("L", true, kNa, kNa, 3.0);
                if (i == 14) h.strategy_close("L");
                if (i == 18) h.strategy_entry("S", false, kNa, kNa, 3.0);
                if (i == 30) h.strategy_close("S");
            }));
    }

    // An intraday loss rule under a held long.
    {
        Setup setup{base_config()};
        setup.intraday_loss = 3.0;
        auto bars = with(wave(40), {mk(15, 100, 100, 95, 96)});
        out.push_back(scenario("IntradayLoss", setup, bars,
            [](QuietHost& h, int i, const Bar&) {
                if (i == 2 || i == 20) h.strategy_entry("L", true);
            }));
    }

    // A filled-orders cap reached by a close-order market entry: the cap's
    // close is deferred to the next opening, which executes it.
    {
        Setup setup{base_config()};
        setup.config.process_orders_on_close = true;
        setup.intraday_cap = 1;
        setup.cap_defers_close = true;
        out.push_back(scenario("IntradayCapDeferred", setup, wave(24),
            [](QuietHost& h, int i, const Bar&) {
                if (i == 3) h.strategy_entry("L", true);
            }));
    }

    // Default-percent stop entries under leverage: the pre-open slice of a
    // stop that is marketable at the open.
    {
        Setup setup{base_config()};
        setup.mintick = 0.01;
        setup.config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        setup.config.default_qty_value = 100.0;
        setup.config.margin_long = 50.0;
        setup.config.margin_short = 50.0;
        auto bars = with(wave(36), {mk(12, 104, 104.5, 96, 97)});
        out.push_back(scenario("PreopenSlice", setup, bars,
            [](QuietHost& h, int i, const Bar&) {
                if (i == 4) h.strategy_entry("E", true, kNa, 103.5);
                if (i == 24) h.strategy_close_all();
            }));
    }

    // Same-bar market batches: two entries and a close issued together.
    {
        Setup setup{base_config()};
        setup.config.pyramiding = 2;
        out.push_back(scenario("SameBarBatch", setup, wave(36),
            [](QuietHost& h, int i, const Bar&) {
                const int phase = i % 9;
                if (phase == 1) {
                    h.strategy_entry("A", true);
                    h.strategy_entry("B", true);
                }
                if (phase == 4) {
                    h.strategy_close("A");
                    h.strategy_entry("S", false);
                }
                if (phase == 7) h.strategy_close_all();
            }));
    }

    // A commissioned full-margin short held past its entry bar (the
    // non-close-order script-close checkpoint).
    {
        Setup setup{base_config()};
        setup.config.commission_type = static_cast<int>(CommissionType::PERCENT);
        setup.config.commission_value = 0.1;
        setup.config.default_qty_value = 5.0;
        out.push_back(scenario("CommissionedShort", setup, wave(32),
            [](QuietHost& h, int i, const Bar&) {
                if (i == 2) h.strategy_entry("S", false);
                if (i == 24) h.strategy_close("S");
            }));
    }

    // Timestamped account FX under a held long.
    {
        Setup setup{base_config()};
        setup.fx_series = true;
        out.push_back(scenario("AccountFx", setup, wave(48),
            [](QuietHost& h, int i, const Bar&) {
                if (i == 2) h.strategy_entry("L", true);
                if (i == 42) h.strategy_close("L");
            }));
    }

    // A stream: a bracket strategy over the warmup, then pushed bars.
    {
        Scenario stream = scenario("Stream", Setup{base_config()}, wave(40),
            [](QuietHost& h, int i, const Bar& bar) {
                const int phase = i % 8;
                if (phase == 1) {
                    h.strategy_entry("W", true);
                    h.strategy_exit("wx", "W", bar.close + 2.0, bar.close - 2.0);
                }
                if (phase == 6) h.strategy_close_all();
            });
        stream.stream_warmup = 16;
        out.push_back(std::move(stream));
    }
    return out;
}

// ── Seeded random strategies ────────────────────────────────────────────
struct Random {
    std::uint64_t state;
    explicit Random(std::uint64_t seed) : state(seed * 0x9E3779B97F4A7C15ull + 1) {}
    std::uint64_t next() {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return state;
    }
    int below(int n) { return static_cast<int>(next() % static_cast<std::uint64_t>(n)); }
    bool chance(int percent) { return below(100) < percent; }
};

Scenario random_scenario(std::uint64_t seed) {
    Random r(seed);
    Setup setup{base_config()};
    auto& c = setup.config;
    c.process_orders_on_close = r.chance(30);
    c.calc_on_order_fills = r.chance(20);
    c.pyramiding = r.below(4);
    const int qty_type = r.below(3);
    if (qty_type == 1) {
        c.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        c.default_qty_value = r.chance(50) ? 100.0 : 25.0;
    } else if (qty_type == 2) {
        c.default_qty_type = static_cast<int>(QtyType::CASH);
        c.default_qty_value = 400.0;
    }
    const double margins[] = {100.0, 100.0, 50.0, 25.0};
    c.margin_long = margins[r.below(4)];
    c.margin_short = margins[r.below(4)];
    c.slippage = r.chance(25) ? 1 : 0;
    const int commission = r.below(3);
    if (commission == 1) {
        c.commission_type = static_cast<int>(CommissionType::PERCENT);
        c.commission_value = 0.1;
    } else if (commission == 2) {
        c.commission_value = 1.0;
    }
    c.close_entries_rule_any = r.chance(20);
    setup.qty_step = r.chance(40) ? 0.25 : 0.0;
    (void)r.next();  // Keep the remaining seeded inputs aligned.
    if (r.chance(15)) setup.intraday_loss = 4.0;

    // A random walk on the tick with occasional gaps and wide bars.
    std::vector<Bar> bars;
    double price = 100.0;
    const int count = 40 + r.below(24);
    for (int i = 0; i < count; ++i) {
        double open = price + 0.25 * (r.below(5) - 2);
        if (r.chance(8)) open += 0.25 * (r.below(33) - 16);
        if (open < 20.0) open = 20.0;
        const double wide = r.chance(10) ? 4.0 : 1.0;
        const double high = open + 0.25 * r.below(static_cast<int>(8 * wide) + 1);
        const double low = open - 0.25 * r.below(static_cast<int>(8 * wide) + 1);
        const double close = low + 0.25 * r.below(static_cast<int>((high - low) / 0.25) + 1);
        bars.push_back(mk(i, open, high, low, close));
        price = close;
    }

    const std::uint64_t script_seed = r.next();
    setup.trail_ticks = 4;
    setup.trail_choices = 8;
    Script script = [script_seed, ticks = setup.trail_ticks, choices = setup.trail_choices]
                    (QuietHost& h, int i, const Bar& bar) {
        // A fill recalculation re-enters the script on its bar: it commands
        // again once at most, so a cascade stays short of Pine's loop guard.
        if (h.repeat() > 1) return;
        Random s(script_seed ^ (static_cast<std::uint64_t>(i) * 0xD1B54A32D192ED03ull)
                 ^ static_cast<std::uint64_t>(h.repeat()));
        if (h.repeat() == 1 && !s.chance(20)) return;
        static const char* const kIds[] = {"L", "S", "A", "B"};
        static const char* const kExits[] = {"X", "Y"};
        const int commands = s.chance(55) ? 1 + s.below(3) : 0;
        // One draw per statement, never two in one call's arguments (see the
        // portability note at the top of this file).
        for (int k = 0; k < commands; ++k) {
            const char* id = kIds[s.below(4)];
            const bool is_long = s.chance(55);
            const double off = 0.25 * (1 + s.below(12));
            const int command = s.below(12);
            if (command < 5 || command == 11) h.turn_id(id, is_long);
            switch (command) {
            case 0: case 1:
                h.strategy_entry(id, is_long);
                break;
            case 2:
                h.strategy_entry(id, is_long, is_long ? bar.close - off : bar.close + off);
                break;
            case 3:
                h.strategy_entry(id, is_long, kNa, is_long ? bar.close + off : bar.close - off);
                break;
            case 4: {
                const double qty = 1.0 + s.below(3);
                const char* const oca = s.chance(30) ? "g" : "";
                const int oca_type = s.chance(30) ? 1 + s.below(2) : 0;
                h.strategy_entry(id, is_long, kNa, kNa, qty, "", oca, oca_type);
                break;
            }
            case 5: case 6: {
                const double limit = s.chance(70) ? bar.close + off : kNa;
                const double stop = s.chance(70) ? bar.close - off : kNa;
                h.strategy_exit(kExits[s.below(2)], id, limit, stop);
                break;
            }
            case 7: {
                const char* const exit_id = kExits[s.below(2)];
                const double trail_points = ticks + s.below(choices);
                const double trail_offset = 1.0 + s.below(4);
                h.strategy_exit(exit_id, id, kNa, kNa, trail_points, trail_offset);
                break;
            }
            case 8:
                if (s.chance(50)) h.strategy_close(id, "", kNa, kNa, false, 1);
                else h.strategy_close(id, "", kNa, 50.0, false, 2);
                break;
            case 9:
                if (s.chance(50)) h.strategy_close_all();
                else h.strategy_cancel(id);
                break;
            case 10:
                if (s.chance(50)) h.strategy_cancel_all();
                else h.strategy_exit(kExits[s.below(2)], "", bar.close + off, bar.close - off);
                break;
            default: {
                const double qty = 1.0 + s.below(2);
                const double limit =
                    s.chance(50) ? (is_long ? bar.close - off : bar.close + off) : kNa;
                h.strategy_order(id, is_long, qty, limit);
                break;
            }
            }
        }
    };
    char name[32];
    std::snprintf(name, sizeof name, "Random%02" PRIu64, seed);
    return Scenario{name, setup, std::move(bars), std::move(script)};
}

constexpr int kRandomScenarios = 48;

std::vector<Scenario> battery() {
    auto out = fixtures();
    for (int seed = 1; seed <= kRandomScenarios; ++seed)
        out.push_back(random_scenario(static_cast<std::uint64_t>(seed)));
    return out;
}

// ── One run and its observations ────────────────────────────────────────
struct Observed {
    std::vector<std::uint64_t> boundary;
    std::vector<std::uint64_t> rows;
    std::uint64_t final_hash = 0;
    std::uint64_t continuation = 0;
    std::vector<Trade> trades;
    std::string error;
    int compared = 0;
};

bool runnable(const Scenario& s, bool magnifier) {
    // A stream has no magnifier; the FX curve refuses one.
    return !magnifier || (s.stream_warmup == 0 && !s.setup.fx_series);
}

int compare_equity(const std::string& run, const pf_equity_stats_t& actual,
                   const Reference& reference) {
    static_assert(sizeof(pf_equity_stats_t) == 15 * sizeof(double), "fifteen doubles");
    const auto& expected = reference.required;
    const auto before = checks;
#define CHECK_FIELD(field) check_value(run, #field, actual.field, expected.field)
    CHECK_FIELD(buy_hold_return);
    CHECK_FIELD(buy_hold_return_pct);
    CHECK_FIELD(sharpe_monthly);
    CHECK_FIELD(sortino_monthly);
    CHECK_FIELD(sharpe_bar);
    CHECK_FIELD(sortino_bar);
    CHECK_FIELD(cagr);
    CHECK_FIELD(time_in_market_pct);
    CHECK_FIELD(open_pl);
#undef CHECK_FIELD
    const auto path_field = [&](const char* field, double value, double required, double possible) {
        if (std::memcmp(&required, &possible, sizeof(double)) == 0)
            return check_value(run, field, value, required);
        std::fprintf(stderr, "NOT COMPARED %s %s unresolved halt or fill round: "
                     "required=%.17g possible=%.17g actual=%.17g\n",
                     run.c_str(), field, required, possible, value);
    };
#define CHECK_PATH(field) path_field(#field, actual.field, expected.field, reference.possible.field)
    CHECK_PATH(max_equity_drawdown);
    CHECK_PATH(max_equity_drawdown_pct);
    CHECK_PATH(max_equity_runup);
    CHECK_PATH(max_equity_runup_pct);
    CHECK_PATH(calmar);
    CHECK_PATH(recovery_factor);
#undef CHECK_PATH
    return checks - before;
}

Observed observe(const Scenario& s, bool magnifier, bool recording, bool portable,
                 std::vector<RecordedRowFields>* transcript_rows = nullptr) {
    QuietHost host(s, portable, recording);
    if (recording) host.transcript_rows = transcript_rows;
    const int n = static_cast<int>(s.bars.size());
    if (s.stream_warmup > 0) {
        CHECK(host.stream_begin(s.bars.data(), s.stream_warmup, "1"));
        for (int i = s.stream_warmup; i < n; ++i) CHECK(host.stream_push_bar(s.bars[i]));
        CHECK(host.stream_end());
    } else if (magnifier) {
        host.run(s.bars.data(), n, "", "", true, 4, MagnifierDistribution::ENDPOINTS);
    } else {
        host.run(s.bars.data(), n);
    }
    if (host.transcript_rows) {
        host.finish_transcript_row();
        host.transcript_rows = nullptr;
    }
    Observed out;
    out.error = host.last_error();
    out.boundary = host.boundary;
    const auto run = s.name + " mag=" + std::to_string(magnifier) + " rec=" + std::to_string(recording);
    // The reference below covers every bar, so a run that stops early can't match it.
    if (!out.error.empty()) std::fprintf(stderr, "FAIL %s stopped: %s\n", run.c_str(), out.error.c_str());
    CHECK(out.error.empty());
    Reference expected{};
    try {
        expected = reference_equity(s.setup, s.bars, host.bookings);
    } catch (const std::logic_error& error) {
        std::fprintf(stderr, "NOT COMPARED %s fills: %s\n", run.c_str(), error.what());
        throw;
    }
    const auto* overflow = report_failure_checks::annualization_overflow(expected.required);
    ReportC report{};
    bool rejected = false;
    try {
        host.fill_report(&report);
        if (overflow)
            std::fprintf(stderr, "FAIL %s %s actual=report expected=nonfinite\n", run.c_str(), overflow);
        CHECK(overflow == nullptr);
    } catch (const std::exception& error) {
        if (!overflow || !report_failure_checks::is_nonfinite(error, overflow)) {
            std::fprintf(stderr, "FAIL %s report actual=%s expected=%s\n",
                         run.c_str(), error.what(), overflow ? overflow : "finite result");
            BacktestEngine::free_report(&report);
            throw;
        }
        CHECK(report_failure_checks::is_nonfinite(error, overflow));
        rejected = true;
    }
    if (rejected) {
        // Metric assembly precedes the report's hash-array copy. Read the
        // recorded execution rows directly after checking the report failure.
        out.rows = host.recorded_hashes();
    } else {
        out.compared = compare_equity(run, report.metrics.equity, expected);
        for (std::int64_t i = 0; i < report.broker_state_hash_len; ++i)
            out.rows.push_back(report.broker_state_hash[i]);
        CHECK(out.rows == host.recorded_hashes());
    }
    BacktestEngine::free_report(&report);
    out.final_hash = host.broker_state_hash();
    if (!portable) out.continuation = host.continuation();
    out.trades.assign(host.rows().begin(), host.rows().end());
    return out;
}

struct Fnv {
    std::uint64_t h = 1469598103934665603ull;
    void bytes(const void* p, std::size_t n) {
        const auto* c = static_cast<const unsigned char*>(p);
        for (std::size_t i = 0; i < n; ++i) { h ^= c[i]; h *= 1099511628211ull; }
    }
    template <class T> void v(T x) { bytes(&x, sizeof x); }
    void s(const std::string& x) { v(x.size()); bytes(x.data(), x.size()); }
};

void fold_trade(Fnv& f, const Trade& t) {
    f.v(t.entry_time); f.v(t.exit_time); f.v(t.entry_price); f.v(t.exit_price);
    f.v(t.qty); f.v(t.pnl); f.v(t.pnl_pct); f.v(t.is_long); f.v(t.entry_bar_index);
    f.v(t.exit_bar_index); f.s(t.entry_id); f.s(t.entry_comment); f.s(t.exit_comment);
    f.s(t.exit_id); f.v(t.exit_from_bracket); f.v(t.max_runup); f.v(t.max_drawdown);
    f.v(t.commission); f.v(t.entry_incarnation); f.v(t.open_at_end);
    f.v(static_cast<int>(t.close_cause));
}

struct RunKey {
    const Scenario* scenario;
    bool magnifier;
    bool recording;
};

std::vector<RunKey> runs(const std::vector<Scenario>& all) {
    std::vector<RunKey> out;
    for (const auto& s : all) {
        for (const bool magnifier : {false, true}) {
            if (!runnable(s, magnifier)) continue;
            for (const bool recording : {true, false}) out.push_back({&s, magnifier, recording});
        }
    }
    return out;
}

// ── The transcript the differential row compares ────────────────────────
void print_transcript() {
    const auto all = battery();
    for (const auto& key : runs(all)) {
        std::vector<RecordedRowFields> fields;
        const Observed o = observe(*key.scenario, key.magnifier, key.recording, false, &fields);
        std::printf("run %s mag=%d rec=%d error=[%s]\n", key.scenario->name.c_str(),
                    key.magnifier ? 1 : 0, key.recording ? 1 : 0, o.error.c_str());
        for (std::size_t i = 0; i < o.boundary.size(); ++i)
            std::printf("  source %zu %016" PRIx64 "\n", i, o.boundary[i]);
        for (std::size_t i = 0; i < o.rows.size(); ++i) {
            std::printf("  row %zu %016" PRIx64 "\n", i, o.rows[i]);
            const auto& r = fields[i];
            std::printf("  row_fields %zu bar=%d time=%" PRId64 " mark=%.17g units=%.17g"
                        " average=%.17g lots=%zu pending=%d closed=%zu\n",
                        i, r.bar, r.time, r.mark, r.position.signed_units, r.position.average_price,
                        r.position.lot_count, r.pending, r.closed);
        }
        std::printf("  final %016" PRIx64 " continuation %016" PRIx64 "\n",
                    o.final_hash, o.continuation);
        for (const auto& t : o.trades) {
            Fnv f;
            fold_trade(f, t);
            std::printf("  trade %s->%s %" PRId64 " %" PRId64 " %.17g %.17g %.17g %.17g %016" PRIx64 "\n",
                        t.entry_id.c_str(), t.exit_id.c_str(), t.entry_time, t.exit_time,
                        t.entry_price, t.exit_price, t.qty, t.pnl, f.h);
            std::printf("  trade_fields entry_id=[%s] exit_id=[%s] entry_comment=[%s] exit_comment=[%s]"
                        " entry_bar=%d exit_bar=%d entry_time=%" PRId64 " exit_time=%" PRId64
                        " entry_price=%.17g exit_price=%.17g qty=%.17g pnl=%.17g pnl_pct=%.17g"
                        " long=%d bracket=%d runup=%.17g drawdown=%.17g commission=%.17g"
                        " incarnation=%" PRIu64 " open_at_end=%d close_cause=%d\n",
                        t.entry_id.c_str(), t.exit_id.c_str(), t.entry_comment.c_str(), t.exit_comment.c_str(),
                        t.entry_bar_index, t.exit_bar_index, t.entry_time, t.exit_time, t.entry_price,
                        t.exit_price, t.qty, t.pnl, t.pnl_pct, t.is_long, t.exit_from_bracket,
                        t.max_runup, t.max_drawdown, t.commission, t.entry_incarnation, t.open_at_end,
                        static_cast<int>(t.close_cause));
        }
    }
}

// ── The cost row: what a bar with nothing to act on allocates ───────────
// Four books that rest untouched through a stretch of bars: nothing live; a
// held long with no order; a held long under a bracket that rests unmet; a
// flat pair of stop entries that rests unmet. Every stretch bar is counted
// from the end of one script evaluation to the start of the next -- the
// publication's drains, the close hooks, the next bar's input, open hooks,
// path matching and receipt reads. On such a bar the kernel does the same
// work whatever the book (no event is recorded; its logs are sized for the
// run at begin), so the three live books must allocate exactly what the
// book with nothing live allocates: its own amortized report growth and,
// under the magnifier, its samples. Before the gates the adapter's hooks
// copied the live roster, collected candidates and built the book's key
// set on every one of those bars.
struct CostBook {
    const char* name;
    Script script;
};

std::vector<CostBook> cost_books() {
    return {
        {"nothing live", [](QuietHost&, int, const Bar&) {}},
        {"held long", [](QuietHost& h, int i, const Bar&) {
             if (i == 1) h.strategy_entry("H", true);
         }},
        {"held long under a bracket", [](QuietHost& h, int i, const Bar& bar) {
             if (i == 1) {
                 h.strategy_entry("H", true);
                 h.strategy_exit("hx", "H", bar.close + 20.0, bar.close - 20.0);
             }
         }},
        {"flat stop pair", [](QuietHost& h, int i, const Bar& bar) {
             if (i == 1) {
                 h.strategy_entry("up", true, kNa, bar.close + 20.0);
                 h.strategy_entry("dn", false, kNa, bar.close - 20.0);
             }
         }},
    };
}

void quiet_bars_allocate_nothing() {
    constexpr std::size_t kFirstQuietBar = 4;
    for (const bool magnifier : {false, true}) {
        std::size_t nothing_live = 0;
        for (const auto& book : cost_books()) {
            const Scenario s = scenario(book.name, Setup{base_config()}, wave(48), book.script);
            QuietHost host(s, true, false);
            allocations = 0;
            count_allocations = true;
            if (magnifier) {
                host.run(s.bars.data(), static_cast<int>(s.bars.size()), "", "", true, 4,
                         MagnifierDistribution::ENDPOINTS);
            } else {
                host.run(s.bars.data(), static_cast<int>(s.bars.size()));
            }
            count_allocations = false;
            CHECK(host.last_error().empty());
            CHECK(host.quiet_allocations.size() == s.bars.size());
            std::size_t stretch = 0;
            for (std::size_t k = kFirstQuietBar; k < host.quiet_allocations.size(); ++k)
                stretch += host.quiet_allocations[k];
            if (std::string(book.name) == "nothing live") nothing_live = stretch;
            std::printf("  cost %-26s magnifier %-3s: %zu quiet bars allocate %zu "
                        "(nothing live: %zu)\n", book.name, magnifier ? "on" : "off",
                        host.quiet_allocations.size() - kFirstQuietBar, stretch, nothing_live);
            CHECK(stretch == nothing_live);
        }
    }
}

#if !defined(PINEFORGE_QUIET_BAR_WITNESS_PROBE)
// The differential test compares both builds' trades and positions. Here
// observe checks each report against the fills and bars, including overflow.
void check_reports_and_margin_calls() {
    const auto all = battery();
    std::size_t margin_calls = 0;
    int partial = 0;
    for (const auto& key : runs(all)) {
        const Observed observed = observe(*key.scenario, key.magnifier, key.recording, true);
        if (observed.compared < 15) ++partial;
        for (const auto& trade : observed.trades)
            if (trade.exit_comment == "Margin call") ++margin_calls;
    }
    std::printf("  margin calls: %zu\n", margin_calls);
    std::printf("  runs without a full equity comparison: %d\n", partial);
    CHECK(margin_calls >= 10);
}
#endif

#if defined(PINEFORGE_QUIET_BAR_WITNESS_PROBE)
// ── The probe rows (built on the probed source layer) ──────────────────
// Retired, not replaced: the hook-name table size check and the per-hook
// "every gate is taken both ways" count. Internal 1.16.0 adapter counter;
// the order machine has no such table.
void quiet_bars_preserve_the_book() {
    for (const bool magnifier : {false, true}) {
        auto all = fixtures();
        CHECK(all[0].name == "Quiet" && all[1].name == "HoldLongFull");
        for (int held : {0, 1}) {
            auto& fixture = all[held];
            const auto script = fixture.script;
            order_machine::Ticket ticket = 0;
            std::size_t quiet = 0;
            fixture.script = [&](QuietHost& host, int i, const Bar& bar) {
                // The held fixture enters at 2 and closes at 30.
                if (!held || (i >= 3 && i < 30)) {
                    const auto& s = host.machine_state();
                    CHECK(host.fills == static_cast<std::uint64_t>(held));
                    CHECK(host.live_position_size() == (held ? 90.0 : 0.0));
                    CHECK(s.orders.empty() && s.cover.empty() && host.pending_order_count() == 0);
                    CHECK(s.lots.size() == static_cast<std::size_t>(held));
                    if (held && !s.lots.empty()) {
                        if (!quiet) ticket = s.lots.front().number;
                        CHECK(s.lots.front().number == ticket && s.lots.front().exits.empty());
                    }
                    CHECK(s.tail == ticket);
                    ++quiet;
                }
                script(host, i, bar);
            };
            const auto o = observe(fixture, magnifier, false, true);
            CHECK(o.error.empty());
            CHECK(o.boundary.size() == fixture.bars.size());
            CHECK(quiet == (held ? 27u : fixture.bars.size()));
            if (!held) {
                CHECK(o.trades.empty());
            } else {
                CHECK(o.trades.size() == 1 && o.trades.front().qty == 90.0);
            }
        }
    }
}

void live_books_do_issue_work() {
    const auto all = battery();
    for (const auto& key : runs(all)) (void)observe(*key.scenario, key.magnifier, key.recording, true);
    // Positive controls: a trail attached to a held lot and a chain of
    // actual openings. Neither needs a terminal report row to prove a fill.
    Setup setup{base_config()};
    setup.config.margin_short = 0.0;
    setup.qty_step = 0.25;
    setup.trail_ticks = 40;
    bool attached = false;
    const auto trail = scenario("CarriedLongTrail", setup, wave(8),
        [&](QuietHost& h, int i, const Bar&) {
            if (i == 0) {
                h.strategy_entry("held", true);
                h.strategy_exit("trail", "held", kNa, kNa, setup.trail_ticks, 4.0);
            }
            const auto& s = h.machine_state();
            if (h.fills && s.lots.size() == 1 && s.lots.front().exits.size() == 1)
                attached |= s.lots.front().exits.front().terms.key == "trail";
        });
    const auto trailed = observe(trail, false, false, true);
    CHECK(trailed.error.empty() && attached);
    // On a chart bar nothing waits for the next open any more. With the
    // magnifier an order sent after a fill at the second extreme still does.
    // Every calculation of bars 1 and 2 sends one entry, each with its own id.
    Setup chain_setup{base_config()};
    chain_setup.config.calc_on_order_fills = true;
    chain_setup.config.pyramiding = 8;
    bool added_lots = false;
    const auto chain = scenario("EntryAfterEachFill", chain_setup, wave(8),
        [&](QuietHost& h, int i, const Bar&) {
            added_lots |= h.fills >= 2 && h.machine_state().lots.size() >= 2;
            if (i == 1 || i == 2) h.strategy_entry("add" + std::to_string(10 * i + h.repeat()), true);
        });
    const auto added = observe(chain, true, false, true);
    CHECK(added.error.empty() && added_lots);
}
#endif

}  // namespace

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "";
    if (mode != "cost") {
        check_hand_walks();
        if (failures) return 1;
    }
    if (mode == "transcript") {
        print_transcript();
        return failures == 0 ? 0 : 1;
    }
    if (mode == "cost") {
        quiet_bars_allocate_nothing();
    } else {
#if defined(PINEFORGE_QUIET_BAR_WITNESS_PROBE)
        quiet_bars_preserve_the_book();
        live_books_do_issue_work();
#else
        check_reports_and_margin_calls();
        quiet_bars_allocate_nothing();
#endif
    }
    if (failures == 0) {
        std::printf("test_adapter_quiet_bar: ok (%d checks)\n", checks);
        return 0;
    }
    std::fprintf(stderr, "test_adapter_quiet_bar: %d of %d checks failed\n", failures, checks);
    return 1;
}
