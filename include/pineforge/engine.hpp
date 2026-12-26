#pragma once
#include <atomic>
#include <bitset>
#include <deque>
#include <vector>
#include <string>
#include <string_view>
#include <cstddef>
#include <cstdint>
#include <cmath>
#include <ctime>
#include <iterator>
#include <limits>
#include <memory>
#include <utility>
#include <set>
#include <algorithm>
#include <unordered_map>
#include <unordered_set>
#include <stdexcept>
#include <optional>
#include <functional>
#include <type_traits>
#include <tuple>
#include <pineforge/execution_consumer.hpp>
#include "na.hpp"
#include "bar.hpp"
#include "quantity_intent.hpp"
#include "execution.hpp"
#include "execution_close_scope.hpp"
#include "execution_close_selection.hpp"
#include "execution_projection.hpp"
#include "execution_reverse_to.hpp"
#include "order_action.hpp"
#include "price_grid.hpp"
#include "order_values.hpp"
#include "order_birth.hpp"
#include "series.hpp"
#include "timeframe.hpp"
#include "magnifier.hpp"
#include "session_time.hpp"
#include <pineforge/trade_ledger.hpp>
#include <pineforge/report_sequence.hpp>
// Suppress per-strategy function declarations (strategy_create, run_backtest, etc.) whose pf_*_t parameter types conflict with the internal C++ types
// used in codegen-emitted extern "C" blocks that include this header.
// NOTE: this macro leaks into every TU that includes engine.hpp; include pineforge.h FIRST
// in any TU that needs the per-strategy declarations (see src/c_abi.cpp).
#define PINEFORGE_NO_STRATEGY_DECLS
// Angle-bracket form is the installed public path (deliberate).
#include <pineforge/pineforge.h>
#include <pineforge/report_mode.h>
#include <pineforge/report_pages.hpp>
#include <pineforge/metrics_fold.hpp>
#include <pineforge/report_sink_writer.hpp>
#include <pineforge/detail/diagnostic_input.hpp>
#include <pineforge/detail/live_rows.hpp>
#include <pineforge/detail/output_column.hpp>
#include <pineforge/detail/pinned_bytes.hpp>
#include <pineforge/detail/row_list.hpp>
#include <pineforge/detail/scratch_slab.hpp>
#include <pineforge/runtime_context.hpp>
#include <pineforge/run_failure.hpp>
// Generated script lifecycle users must be rebuilt against this runtime.
// These internal C++ capabilities change no public C POD or C signature.
#define PINEFORGE_HAS_TRADE_HISTORY_POLICY_V1 1
#define PINEFORGE_HAS_SCRIPT_RUN_PREPARE_V1 1
#define PINEFORGE_HAS_NATIVE_LIVE_V1 1
#define PINEFORGE_HAS_EQUITY_METRICS_FOLD_V1 1
namespace pineforge {
namespace detail {
struct StagedLot;
class TraceNames {
    struct State;
    std::shared_ptr<State> state_;
    std::size_t count_ = 0;
public:
    void clear() noexcept { state_.reset(); count_ = 0; }
    std::size_t size() const noexcept { return count_; }
    std::size_t resident_bytes() const noexcept;
    std::int32_t intern(const std::string&, std::size_t, const std::string&, const ScratchIoPolicy&);
    std::string_view view(std::size_t) const;
    std::string operator[](std::size_t i) const { return std::string(view(i)); }
};
} // namespace detail
struct CacheCapacity;
struct CacheDefaults;
struct TradeCachePolicy;
namespace metrics { struct ScratchCurveRegion; }
enum class PositionSide { FLAT, LONG, SHORT };
namespace report_sink { class ScratchCurveWriter; }
namespace save {
class Writer;
class Reader;
}
namespace report {
class SelectedReportStream;
class ReportReplay;
struct ReplayBalance;
enum class EquityBasis : std::uint8_t;
}
// Physical emulator lot entry/exit in execution order; no range-end report rows. A reversal may produce several exits followed by an entry.
struct StreamOrderAction {
    uint64_t sequence = 0;
    int64_t timestamp_ms = 0;
    int32_t bar_index = 0;
    bool is_entry = false;
    bool is_long = false;
    double quantity = 0.0;
    double price = 0.0;
    std::string order_id;
    std::string comment;
    uint64_t entry_incarnation = 0;
    size_t closed_trade_index = static_cast<size_t>(-1); // engine-private provenance
};

namespace detail {
class StreamActions {
    struct State;
    std::shared_ptr<State> state_;
    std::size_t count_ = 0;
    State& edit();
public:
    void prepare(std::size_t extra, std::size_t bytes, const std::string&, const ScratchIoPolicy&);
    void reserve(std::size_t count);
    void push_back(const StreamOrderAction&);
    std::optional<std::size_t> exit_trade(std::size_t) const;
    void comment(std::size_t, const std::string&);
    std::size_t size() const noexcept { return count_; }
    std::size_t resident_bytes() const noexcept;
    void clear() noexcept { count_ = 0; state_.reset(); }
    pf_stream_order_action_t view(std::size_t) const;
    // The caller owns the action and both strings.
    StreamOrderAction at(std::size_t) const;
    StreamOrderAction front() const { return at(0); }
    bool empty() const noexcept { return !count_; }
    StreamOrderAction operator[](std::size_t) const;
    struct Iterator {
        const StreamActions* owner;
        std::size_t index;
        StreamOrderAction operator*() const { return (*owner)[index]; }
        Iterator& operator++() { ++index; return *this; }
        bool operator!=(const Iterator& other) const { return index != other.index; }
    };
    Iterator begin() const { return {this,0}; }
    Iterator end() const { return {this,count_}; }
};
static_assert(sizeof(StreamActions) == sizeof(std::vector<StreamOrderAction>));
}

namespace internal {
inline double nearest_grid_price(double price, double tick) noexcept {
    if (std::isnan(price) || tick <= 0.0) return price;
    return decimal_tick_price(std::floor(price / tick + 0.5), tick);
}

inline double return_percent(double amount, double cost, double missing) noexcept {
    return cost == 0.0 ? missing : amount / cost * 100.0 + 0.0;
}

// A preview takes a copy. Both it and the book visit rows in ledger order.
struct ProfitSums {
    double gains = 0.0;
    double losses = 0.0;
    double all = 0.0; // every row in one sum
    order_action::Arithmetic how = order_action::Arithmetic::TenDigits;

    static ProfitSums from_result(double pnl) noexcept {
        ProfitSums sums;
        sums.add(pnl);
        return sums;
    }
    void add(double pnl) noexcept {
        (pnl > 0.0 ? gains : losses) += pnl;
        all += pnl;
    }
    // One sum and two sums of the same rows can end in other last bits.
    double net() const noexcept {
        return how == order_action::Arithmetic::Plain ? all : gains + losses;
    }
    // The same where the losses also hold these fees of open lots.
    double net(double fees) const noexcept { return gains - (fees - losses); }
    bool finite() const noexcept {
        return std::isfinite(gains) && std::isfinite(losses) && std::isfinite(net());
    }
};

// A trade list ends at the account's net profit: its signed sum less the fees that the
// open lots carry, or its gains less the losses that hold these fees.
template<class Fold>
double close_total(const Fold& list, double fees, bool in_losses) noexcept {
    return in_losses ? ProfitSums{list.gains, list.losses}.net(fees) : list.pnl_sum - fees;
}
}

// ────────────────────────────────────────────────────────────────────
// Host-owned per-lot excursion accounting (RULING A48, one generic
// capability).  A host that declares ownership of a lot's favorable/adverse
// excursion supplies the closed-lot result from its own sampler; the kernel
// then neither samples excursion at matched trigger prices nor folds bar-path
// extremes into the closing row.  Everything below is source-blind: the facts
// are the lot's own booking coordinates plus the carried extremes, and the
// result is the two magnitudes the row reports, recorded exactly as answered
// (the row's account currency; any reporting basis is the owner's to apply).
// ────────────────────────────────────────────────────────────────────
struct ClosedLotExcursionFacts {
    uint64_t entry_incarnation = 0;
    int64_t entry_time_ms = 0;
    double entry_price = 0.0;
    double lot_qty = 0.0;
    double closed_qty = 0.0;
    double fill_price = 0.0;
    double carried_favorable = 0.0;
    double carried_adverse = 0.0;
    bool is_long = true;
    int entry_bar_index = -1;
    int exit_bar_index = -1;
    // The lot's own entry-bar excursion masks (PyramidEntry): the booking
    // facts of a priced intrabar fill, carried across the boundary so the
    // owner never has to be reachable from the closing row.
    bool entry_bar_high_masked = false;
    bool entry_bar_low_masked = false;
    // The closed slice's share of the lot's entry commission, in account
    // currency: the entry half of the closing row's `commission`.
    double entry_commission = 0.0;
    // The account-currency rate the closing row converts at: the rate its
    // P&L and its own excursion columns take, so an owner answering in the
    // row's currency converts at it too.
    double account_fx = 1.0;
};

struct ClosedLotExcursion {
    double favorable = 0.0;
    double adverse = 0.0;
};

using LotExcursionHook = std::function<ClosedLotExcursion(const ClosedLotExcursionFacts&)>;

// Where an opened lot's own fill sits on its entry bar's modeled path — the
// entry-side half of the excursion capability above, and the only thing the
// owner of a lot's excursion has to say about it.  OnPath names a fill at a
// price the path reaches, so the kernel derives which end (if either) the
// path had already reached before it; AfterPath names a fill at the bar's
// closing point, after the whole path, so both ends precede it.  The geometry
// is the kernel's: which leg is walked first and where a price is first
// touched are the same rules the matcher uses, and a host that forces the leg
// order does it once, through NativeRunSpec::path_order.
enum class OpenedLotFillPoint : std::uint8_t {
    OnPath = 0,
    AfterPath = 1,
};

struct PyramidEntry {
    double price;
    int64_t time;
    double qty = 0.0;
    std::string entry_id;
    int entry_bar_index = -1;
    std::string entry_comment;
    double max_runup = 0.0;
    double max_drawdown = 0.0;
    // The lot's entry-bar excursion mask: which end of its entry bar the
    // modeled path had already reached before the lot's own opening fill.
    // The kernel derives both flags from the bar's path, walked in the leg
    // order the run declares, when the lot's excursion owner declares where
    // its fill sat (declare_opened_lot_entry_bar_mask), and hands them back
    // on the closing row's ClosedLotExcursionFacts; no kernel sampler reads
    // them. Both default false (nothing declared masks nothing).
    bool skip_entry_bar_high = false;
    bool skip_entry_bar_low = false;
    // The opening fee that still lies on this lot, in account currency.
    double entry_commission_account = 0.0;
    // Monotonic per-run identity of the request record object whose broker fill
    // created this physical lot. Unlike Pine's user-visible entry_id, an
    // incarnation is never reused by same-id replacements or later calls.
    // Every partial-close fragment copied from this lot therefore retains the
    // same physical-entry provenance. Zero is reserved for legacy/test-only
    // synthetic lots that were not created by a request record.
    uint64_t entry_incarnation = 0;
    // Percentages sampled by the lot owner, independent of the cash
    // extremes and the quantity remaining. NaN means no separate sample.
    double sampled_max_runup_pct = std::numeric_limits<double>::quiet_NaN();
    double sampled_max_drawdown_pct = std::numeric_limits<double>::quiet_NaN();
    // Number of rows already closed when this lot entered, even on a tie.
    uint64_t closes_before_entry = 0;
    // Paid at the opening for this count, by default one unit. Every cut is a share of it.
    // Where money isn't rounded, a cut puts what is left of both here for the next one.
    double entry_commission_paid = 0.0;
    double entry_commission_count = order_action::scaled_quantity_count(1.0);
    // What was paid as it was booked, so already rounded. An amount that somebody
    // assigned differs from it. It changes no result: only what is asked again.
    double entry_commission_booked = std::numeric_limits<double>::quiet_NaN();
    // The sizes as asked for, openings less closes, can leave a little more or
    // less than qty. This is the difference, in 0.00000001 of a unit.
    double uncounted = 0.0;
    // The size that pays all of what was booked: the lot's own until a close takes a part.
    double entry_commission_size = std::numeric_limits<double>::quiet_NaN();

    void set_entry_commission(order_action::CommissionBasis ticket) {
        const auto basis = ticket.portion(qty);
        entry_commission_account = entry_commission_paid = entry_commission_booked = basis.amount;
        entry_commission_count = basis.count;
        entry_commission_size = basis.whole_size;
    }

    order_action::CommissionBasis entry_commission(
            order_action::Arithmetic how = order_action::Arithmetic::TenDigits) const {
        order_action::CommissionBasis basis{entry_commission_paid, entry_commission_count,
                                            entry_commission_paid == entry_commission_booked, how};
        if (basis.rounded) basis.whole_size = entry_commission_size;
        return basis;
    }

    double unit_fee() const {
        return entry_fee(1);
    }

    // Does a part of this size pay all of what was booked? portion() says so too.
    bool pays_all(double part) const {
        return part == entry_commission_size && part != 0.0
            && entry_commission_paid == entry_commission_booked;
    }

    double entry_fee(double part,
                     order_action::Arithmetic how = order_action::Arithmetic::TenDigits) const {
        if (part == 0.0) return 0.0;
        if (pays_all(part)) return entry_commission_paid;
        return order_action::commission_share(entry_commission(how), part);
    }

    // Looks at the lowest and the highest of some prices. A lot is at its best at one of
    // the two and at its worst at the other.
    void look(double low, double high, bool is_long) noexcept {
        const double best = is_long ? high - price : price - low;
        const double worst = is_long ? low - price : price - high;
        max_runup = std::max(max_runup, std::max(0.0, best * qty));
        max_drawdown = std::max(max_drawdown, std::max(0.0, -(worst * qty)));
    }
};

struct Trade {
    int64_t entry_time;
    int64_t exit_time;
    double entry_price;
    double exit_price;
    double qty;
    double pnl;
    double pnl_pct;
    bool is_long;
    int entry_bar_index = -1;
    int exit_bar_index = -1;
    std::string entry_id;
    std::string entry_comment;
    std::string exit_comment;
    std::string exit_id;
    // The order link marks each trade closed by a bracket leg as it settles
    // the fill. For a native bracket the fill carries its own close_cause.
    // closed_trade_close_cause() uses this mark only when the row has no
    // recorded cause and is not a range-end mark.
    bool exit_from_bracket = false;
    double max_runup = 0.0;
    double max_drawdown = 0.0;
    double commission = 0.0; // Fees paid on this row; entry share only while open.
    // Physical-entry provenance copied from PyramidEntry. This is deliberately
    // separate from entry_id: Pine permits user-visible IDs to be reused.
    uint64_t entry_incarnation = 0;
    // True for the range-end close of a position still open after the final
    // bar -- a report-only mark-to-market row
    // (NativeExecutionConsumer::append_open_position_report_rows); false for
    // every script-driven or bracket exit. Mirrors pf_trade_t::open_at_end.
    bool open_at_end = false;
    // Why this row exited, when the closer knew. A kernel-originated
    // liquidation or risk flatten carries its own cause through the settling
    // execution::Fill, and so does a close its owner's fill armed (Bracket;
    // the relation native_toolkit::submit_bracket builds); a host that runs
    // its own forced-close policy records its cause on the row. Unspecified
    // leaves closed_trade_close_cause() to the generic facts above
    // (open_at_end, exit_from_bracket).
    execution::CloseCause close_cause = execution::CloseCause::Unspecified;
    // The lot's percentage extremes through this slice's exit.
    // NaN when the lot has no separate samples.
    double sampled_max_runup_pct = std::numeric_limits<double>::quiet_NaN();
    double sampled_max_drawdown_pct = std::numeric_limits<double>::quiet_NaN();
    // A transaction and a directed close can have the same label and
    // cause. Keep the sender's intent even when FIFO takes another lot.
    enum class ExitIntent : std::uint8_t { Unspecified, Transact, CloseEntry, ClosePosition };
    ExitIntent exit_intent = ExitIntent::Unspecified;
    // A partial close owns just its share of each fee.
    double entry_commission = 0.0;
    double exit_commission = 0.0; // Estimated at the mark for an open row.
    // Report facts only. A mark adds its own profit to the closed balance.
    double cumulative_pnl = 0.0;
    uint64_t closes_before_entry = 0;
};

namespace detail {
// The tick and the price unit that a mark of the position goes by. Without a tick a price
// counts as it is.
struct MarkStep {
    double tick = 0.0, unit = 0.0;
    double mark(double price) const noexcept {
        return order_action::nearest_tick(price, tick, 0, unit).mark;
    }
    // A price as a result of the position takes it.
    double written(double price) const noexcept { return internal::accounting_price(price, tick, unit); }
};

// The open lots. The list owns one side-table entry. Reallocation moves its strings
// without changing the total. Recount only after copying or compacting.
//
// A price that goes by only widens one range for all of them. What each lot was worth there
// at best and at worst, its max_runup and max_drawdown, is worked out when somebody reads a
// lot and before one changes. A reference to a lot shows what had been worked out when it was
// taken, so take it anew for each question.
class LotBook final : private TextOwner {
    using Lots = RowList<PyramidEntry, Live<PyramidEntry>>;
    using Vector = std::vector<PyramidEntry, Live<PyramidEntry>>;
    struct Range {
        double low = std::numeric_limits<double>::infinity();
        double high = -std::numeric_limits<double>::infinity();
        bool holds(double from, double to) const noexcept { return low <= from && to <= high; }
        void widen(double from, double to) noexcept {
            low = std::min(low, from);
            high = std::max(high, to);
        }
    };
    mutable Lots lots_;
    mutable Range waiting_; // prices the lots have still to look at
    Range seen_;            // since the list last changed: such a price brings nothing new
    MarkStep step_;
    bool is_long_ = false;
    mutable bool waits_ = false;

    static std::size_t bytes(const PyramidEntry& lot) noexcept {
        return string_bytes(lot.entry_id) + string_bytes(lot.entry_comment);
    }
    void recount() noexcept {
        std::size_t total = 0;
        for (const auto& lot : lots_) total += bytes(lot);
        set_text_bytes(total);
    }
    void look_at_waiting() const noexcept;
    // Has the list seen this price alone since it last changed, and is it on its tick?
    bool stands_at(double price) const noexcept {
        return seen_.low == price && seen_.high == price && step_.mark(price) == price;
    }

public:
    using TextOwner::text_bytes; // of all texts outside their rows
    using value_type = PyramidEntry;
    using size_type = Lots::size_type;
    using iterator = Lots::iterator;
    using const_iterator = Lots::const_iterator;

    LotBook() = default;
    LotBook(const LotBook& other) : TextOwner(), lots_(other.read()) { recount(); }
    LotBook(LotBook&&) noexcept = default;
    LotBook& operator=(const LotBook& other) {
        if (this != &other) *this = Vector(other.read());
        return *this;
    }
    LotBook& operator=(LotBook&&) noexcept = default;
    LotBook& operator=(Vector lots) noexcept {
        edit().vector() = std::move(lots);
        recount();
        return *this;
    }

    const Lots& read() const noexcept {
        if (waits_) look_at_waiting();
        return lots_;
    }
    operator const Lots&() const noexcept { return read(); }
    // For whoever can change a lot or the list.
    Lots& edit() noexcept {
        if (waits_) look_at_waiting();
        seen_ = {};
        return lots_;
    }
    // For whoever reads neither max_runup nor max_drawdown: these two can be behind here.
    const Lots& raw() const noexcept { return lots_; }
    // For whoever only makes room for one more.
    Lots& room() noexcept { return lots_; }
    // A lot that a fill takes whole. The others stay as they are. If one price is all that the
    // list has seen, they need not look at it again.
    PyramidEntry& taken(size_type i) noexcept {
        if (waits_) look_at_waiting();
        if (seen_.low != seen_.high) seen_ = {};
        return lots_[i];
    }

    bool empty() const noexcept { return lots_.empty(); }
    size_type size() const noexcept { return lots_.size(); }
    size_type capacity() const noexcept { return lots_.capacity(); }
    void reserve(size_type n) { lots_.reserve(n); }

    const PyramidEntry& operator[](size_type i) const noexcept { return read()[i]; }
    PyramidEntry& operator[](size_type i) noexcept { return edit()[i]; }
    const PyramidEntry& at(size_type i) const { return read().at(i); }
    PyramidEntry& at(size_type i) { return edit().at(i); }
    const PyramidEntry& front() const noexcept { return read().front(); }
    PyramidEntry& front() noexcept { return edit().front(); }
    const PyramidEntry& back() const noexcept { return read().back(); }
    PyramidEntry& back() noexcept { return edit().back(); }
    const PyramidEntry* data() const noexcept { return read().data(); }
    PyramidEntry* data() noexcept { return edit().data(); }
    const_iterator begin() const noexcept { return read().begin(); }
    iterator begin() noexcept { return edit().begin(); }
    const_iterator end() const noexcept { return read().end(); }
    iterator end() noexcept { return edit().end(); }

    void push_back(PyramidEntry&& lot) {
        // The price that it is opened at brings it nothing. If the others have just seen that
        // price and no other one, this goes on to be so.
        const Range own{lot.price, lot.price};
        const bool stands = stands_at(lot.price);
        edit().push_back(std::move(lot));
        if (stands) seen_ = own;
        add_text_bytes(bytes(lots_.back()));
    }
    void push_back(const PyramidEntry& lot) { push_back(PyramidEntry(lot)); }
    template<class... Values>
    PyramidEntry& emplace_back(Values&&... values) {
        auto& lot = edit().emplace_back(std::forward<Values>(values)...);
        add_text_bytes(bytes(lot));
        return lot;
    }
    void pop_back() {
        edit().vector().pop_back();
        recount();
    }
    void clear() noexcept {
        lots_.clear();
        waiting_ = seen_ = {};
        waits_ = false;
        set_text_bytes(0);
    }
    void resize(size_type n) {
        edit().resize(n);
        recount();
    }
    void shrink_to_fit() { lots_.vector().shrink_to_fit(); }
    // Both take what a vector's own take: a lot, so many of one, a range or a list of them.
    template<class... Values>
    void assign(Values&&... values) {
        edit().vector().assign(std::forward<Values>(values)...);
        recount();
    }
    void assign(std::initializer_list<PyramidEntry> lots) {
        edit().vector().assign(lots);
        recount();
    }
    template<class... Values>
    iterator insert(const_iterator at, Values&&... values) {
        const auto place = at - std::as_const(lots_).begin();
        auto& lots = edit().vector();
        const auto first = lots.insert(lots.begin() + place, std::forward<Values>(values)...);
        recount();
        return first;
    }
    iterator insert(const_iterator at, std::initializer_list<PyramidEntry> lots) {
        return insert(at, lots.begin(), lots.end());
    }
    iterator erase(const_iterator first, const_iterator last) {
        const auto next = edit().erase(first, last);
        recount();
        return next;
    }
    iterator erase(const_iterator at) { return erase(at, at + 1); }
    // Of the lots from `first` on and before `end`, those without units leave: the ones that a
    // fill has `taken`, or what a change of the list has emptied.
    void drop_empty(size_type first, size_type end) {
        if (waits_) look_at_waiting();
        auto& lots = lots_;
        const auto from = lots.begin() + static_cast<std::ptrdiff_t>(first);
        const auto to = lots.begin() + static_cast<std::ptrdiff_t>(end);
        const auto gone = [](const PyramidEntry& lot) { return lot.qty == 0; };
        std::size_t texts = 0;
        for (auto lot = from; lot != to; ++lot)
            if (gone(*lot)) texts += bytes(*lot);
        drop_text_bytes(texts);
        lots.erase(std::remove_if(from, to, gone), to);
    }
    void swap(LotBook& other) noexcept {
        edit().vector().swap(other.edit().vector());
        recount();
        other.recount();
    }

    // Do these prices bring nothing new since the list last changed?
    bool has_seen(double low, double high) const noexcept { return seen_.holds(low, high); }
    // A way goes by, with its lowest and its highest price.
    void look(double low, double high, MarkStep step, bool is_long) noexcept {
        seen_.widen(low, high);
        look_ahead(low, high, step, is_long);
    }
    // The same for a bar that the account has still to look at.
    void look_ahead(double low, double high, MarkStep step, bool is_long) noexcept {
        waiting_.widen(low, high);
        step_ = step;
        is_long_ = is_long;
        waits_ = true;
    }
    // The first `count` lots look at a price that is not put on its tick, that of a fill. One
    // that stands behind them was opened at this price.
    void look_at_fill(double price, MarkStep step, bool is_long, size_type count) noexcept {
        step_ = step;
        if (stands_at(price)) return;
        order_action::count_work(&order_action::TradeWork::lot_values, count);
        for (size_type i = 0; i < count; ++i) lots_[i].look(price, price, is_long);
        if (step.mark(price) == price) seen_ = {price, price};
    }
};
inline void make_room(LotBook& lots) { make_room(lots.edit()); }

// An engine slot owns the decoded strings until eviction or handoff. A
// caller receives only the aggregate, with no key or charge attached.
struct TradeSlot final : private TextOwner {
    Trade row;
    template<class Decode>
    TradeSlot(std::in_place_t, Decode decode) : row{} {
        decode(row);
        refresh();
    }
    explicit TradeSlot(Trade value) noexcept : row(std::move(value)) { refresh(); }
    TradeSlot(const TradeSlot& other) : TradeSlot(other.row) {}
    TradeSlot(TradeSlot&&) noexcept = default;
    TradeSlot& operator=(const TradeSlot& other) {
        if (this != &other) *this = TradeSlot(other.row);
        return *this;
    }
    TradeSlot& operator=(TradeSlot&&) noexcept = default;
    void refresh() noexcept {
        set_text_bytes(string_bytes(row.entry_id) + string_bytes(row.entry_comment)
                     + string_bytes(row.exit_id) + string_bytes(row.exit_comment));
    }
};
} // namespace detail

struct TradeC {
    int64_t entry_time;
    int64_t exit_time;
    double entry_price;
    double exit_price;
    double pnl;
    double pnl_pct;
    int is_long;
    // Max Adverse/Favorable Excursion for the whole trade in account currency,
    // net of entry fees. max_runup is the peak favorable amount;
    // max_drawdown is the peak adverse amount.
    double max_runup;
    double max_drawdown;
    double qty;
    double commission;           // mirrors pf_trade_t tail; semantics documented in pineforge.h
    int32_t entry_bar_index;
    int32_t exit_bar_index;
    int32_t open_at_end;         // ABI v3: 1 on the range-end close row (pineforge.h)
    double entry_commission;     // ABI 9: paid share, excluding any modeled exit
};

struct SecurityDiagC {
    int sec_id;
    int64_t feed_count;
    int64_t eval_complete_count;
    int64_t eval_partial_count;
};

// Per-bar runtime trace entry. The transpiler's ``trace`` pragma emits
// ``trace(name, value)`` calls inside the generated ``on_bar`` so the
// validator can replay engine-internal series alongside TradingView's own
// per-bar plot data and pinpoint the bar/filter where divergence appears.
//
// ``name_id`` indexes into ``ReportC::trace_names`` — names are interned
// once per unique label so the per-call cost is push_back of a 24-byte POD
// rather than a string copy.
struct TraceEntryC {
    int64_t timestamp;
    int32_t bar_index;
    int32_t name_id;
    double value;
};

struct ReportC {
    int total_trades;
    TradeC* trades;
    int trades_len;
    double net_profit;
    int64_t input_bars_processed;
    int64_t script_bars_processed;
    int64_t security_feeds_total;
    int64_t security_eval_complete_total;
    int64_t security_eval_partial_total;
    int64_t magnifier_sub_bars_total;
    int64_t magnifier_sample_ticks_total;
    int input_tf_seconds;
    int script_tf_seconds;
    int script_tf_ratio;
    int needs_aggregation;
    int bar_magnifier_enabled;
    SecurityDiagC* security_diag;
    int security_diag_len;
    // Per-bar trace records emitted by ``NativeStrategyHost::trace`` calls. Both
    // arrays are heap-allocated by ``fill_report`` and freed by
    // ``free_report``; both are nullptr / 0-length when tracing was disabled
    // or no calls were made. ``trace_names`` is a flat name table — each
    // ``TraceEntryC.name_id`` indexes into it. Pointers in ``trace_names``
    // are stable C-strings owned by the live ``NativeStrategyHost`` instance
    // (its trace dictionary); they remain valid until ``strategy_free``.
    TraceEntryC* trace;
    int trace_len;
    const char** trace_names;
    int trace_names_len;
    pf_metrics_t metrics;
    pf_equity_point_t* equity_curve;
    int64_t equity_curve_len;
    // ABI v4: per-script-bar broker-state hash (empty unless recording enabled).
    uint64_t* broker_state_hash;
    int64_t   broker_state_hash_len;
};

// Each report mode uses the corresponding value from the C API.
// The provider decides which modes are available.
// Report envelope v1. Data and method declarations do not advertise
// runtime support; ReportC retains the layout introduced in ABI 4.
enum class ReportMode : std::uint32_t {
    FULL = PF_REPORT_MODE_FULL,
    SUMMARY_ONLY = PF_REPORT_MODE_SUMMARY_ONLY,
    STREAMED = PF_REPORT_MODE_STREAMED
};

struct ReportEnvelopeV1 {
    pf_report_metadata_v1 metadata;
    ReportC report;
};

// Engine-side admission input only. CGI emits the versioned module
// declaration alongside strategy.ids.freshPerBar; the loader binds that
// declaration to the actual module/presenter/mark implementation. A missing
// or unknown declaration, or an overridden presenter/mark, means PLAIN=no
// and today's byte-identical curve route.
struct MetricsPlainDeclarationV1 {
    std::uint32_t struct_size = sizeof(MetricsPlainDeclarationV1);
    std::uint32_t version = 1;
    std::uint32_t builtin_presenter = 0;
    std::uint32_t builtin_marks = 0;
    std::uint32_t builtin_scheduler = 0;
    std::uint32_t security_sites = 0;
    std::uint32_t lower_tf_sites = 0;
    std::uint32_t magnifier_declared = 0;
    std::uint32_t calculation_trigger = 0; // NativeCalculationTrigger word
    std::uint32_t calc_on_every_history_tick = 0;
};
struct MetricsPlainInputsV1 {
    const MetricsPlainDeclarationV1* declaration = nullptr;
    std::uint32_t module_contract_bound = 0;
    std::uint32_t historical_batch = 0;
    std::uint32_t equal_resolved_timeframes = 0;
    std::uint32_t timeframe_undetected = 0;
    std::uint32_t begin_bar_magnifier = 0;
    std::uint32_t intrabar_none = 0;
    std::uint32_t pending_selected_window = 0;
    std::uint32_t admitted_selected_window = 0;
    std::uint32_t realtime_tail = 0;
    std::uint32_t probe_suppress_tail_logic = 0;
    std::uint32_t builtin_host_marks = 0;
    std::uint32_t feed_tolerant_passthrough = 0;
    std::uint32_t calculation_trigger = 0;
    std::uint32_t final_admitted_view_bound = 0;
};

static_assert(sizeof(ReportC) == sizeof(pf_report_t),
              "legacy C and C++ report sizes must match");
static_assert(offsetof(ReportEnvelopeV1, report)
                  == offsetof(pf_report_envelope_v1, report),
              "versioned report payload offsets must match");
static_assert(sizeof(ReportEnvelopeV1) == sizeof(pf_report_envelope_v1),
              "versioned C and C++ report sizes must match");

// Reopened here so the row source and the host it borrows live in the same
// ABI epoch (the inline namespace is the same one that holds NativeStrategyHost).
inline namespace engine_script_run_v23 {
class NativeStrategyHost;
class StrategyTrades;

// The terminal range-end row source.
//
// A run that ends with P physical lots open reports one row per lot. The mark
// resolves a host's excursion answers once, retains those numeric facts in
// bounded scratch, and validates every row before publishing the generation.
// Every reader then rebuilds one row at a time from the lot, terminal mark,
// account FX and retained answer through the same builder a full close uses.
// Resident storage is constant in P: no row array and no per-lot string copy.
//
// materialize() lends a C++ result until the next row read. C text accessors
// keep their separate result slots in TradeLedger::report_text.
class OpenReportRowSource {
public:
    OpenReportRowSource() = default;
    explicit OpenReportRowSource(const NativeStrategyHost* owner) : owner_(owner) {}
    OpenReportRowSource(const OpenReportRowSource&) = default;
    OpenReportRowSource& operator=(const OpenReportRowSource&) = default;
    // A new run's terminal mark replaces the previous one; the C accessors'
    // retained rows belong to the replaced generation.
    void clear() noexcept;
    // Rows that count enter the report's totals like closes. The others are
    // listed beside them, with the one fee that is paid, the entry's.
    void begin(double mark_price, std::int64_t mark_time_ms, int interval_index,
               double account_fx, bool was_long, std::size_t count, bool counted = true);
    bool counted() const noexcept { return counted_; }
    bool empty() const noexcept { return size() == 0; }
    std::size_t size() const noexcept { return count_; }
    // The net of the terminal rows, separate from booked profit.
    double pnl() const noexcept;
    // One detached row, built exactly as the range-end append builds it.
    Trade row(std::size_t index) const;
    // Same borrow interval as materialize_report_trade().
    const Trade& materialize(std::size_t index) const;
    const Trade& operator[](std::size_t index) const { return materialize(index); }
    // Reference-oracle seeding only: a synthetic report row with no live lot.
    // Production writers pin a terminal mark instead; the two never coexist
    // because begin() replaces the generation.
    void push_back(const Trade& row);
    void push_back(Trade&& row) { push_back(row); }
    void set_trade_view_cache_bytes(std::size_t bytes);
    std::size_t synthetic_cache_bytes() const;
    std::size_t resident_views() const noexcept { return materialized_.size(); }
    class const_iterator {
    public:
        using iterator_category = std::forward_iterator_tag;
        using value_type = Trade;
        using difference_type = std::ptrdiff_t;
        using reference = Trade;
        using pointer = void;
        const_iterator() = default;
        Trade operator*() const { return source_->row(index_); }
        const_iterator& operator++() { ++index_; return *this; }
        const_iterator operator++(int) { auto old = *this; ++*this; return old; }
        bool operator==(const const_iterator& other) const {
            return source_ == other.source_ && index_ == other.index_;
        }
        bool operator!=(const const_iterator& other) const { return !(*this == other); }
    private:
        friend class OpenReportRowSource;
        const_iterator(const OpenReportRowSource* source, std::size_t index)
            : source_(source), index_(index) {}
        const OpenReportRowSource* source_ = nullptr;
        std::size_t index_ = 0;
    };
    const_iterator begin() const { return const_iterator(this, 0); }
    const_iterator end() const { return const_iterator(this, size()); }
private:
    friend class NativeExecutionConsumer;
    struct OwnedExcursions;
    void retain_survivors(const detail::StagedLot* lots, std::size_t count);
    // Numeric folds don't need to present the entry text.
    template<class Visit>
    void visit_marks(Visit visit) const {
        for (std::size_t i = 0; i < count_; ++i) visit(marked_row(i));
    }
    Trade marked_row(std::size_t index) const;
    Trade build_row(std::size_t index, bool consult_excursion_hook) const;
    const NativeStrategyHost* owner_ = nullptr;
    bool present_ = false;
    bool was_long_ = false;
    bool counted_ = true;
    int interval_index_ = 0;
    double mark_price_ = 0.0;
    std::int64_t mark_time_ms_ = 0;
    double entry_fees_ = 0.0;
    double account_fx_ = 1.0;
    std::size_t count_ = 0;
    double pnl_ = 0.0;
    // Each marked lot keeps the excursions it had when the range ended.
    std::shared_ptr<const OwnedExcursions> excursions_;
    // Reuse a single detached result, including for sparse reads.
    mutable std::deque<detail::TradeSlot> materialized_;
    struct Synthetic;
    std::shared_ptr<Synthetic> synthetic_;
    std::size_t view_bytes_ = TradeLedger::kDefaultMaterializedCacheBytes;
    static_assert(sizeof(synthetic_) + sizeof(view_bytes_) == sizeof(std::vector<Trade>));
    friend class NativeStrategyHost;
    friend class StrategyTrades;
    void release() noexcept;
};
}  // inline namespace engine_script_run_v23

// default_qty_type constants (matches TradingView)
enum class QtyType { FIXED = 0, PERCENT_OF_EQUITY = 1, CASH = 2 };

// A tick size that depends on the price (issue #1189), for any market:
// ascending price thresholds, the tick below each, and the tick at and above
// the last. `ticks` holds one entry more than `thresholds`. Band i is every
// price below thresholds[i] that no earlier band holds, and the last band is
// every price at or above the last threshold, so a price equal to a threshold
// belongs to the band above it. An empty table leaves the scalar tick in force.
struct PriceTickTable {
    std::vector<double> thresholds;
    std::vector<double> ticks;

    bool empty() const noexcept { return ticks.empty(); }
    // The tick of the band that holds `price`; NaN when there is no table. A
    // price that is not finite has no band of its own and reads the lowest.
    double tick_at(double price) const noexcept {
        if (ticks.empty()) return std::numeric_limits<double>::quiet_NaN();
        std::size_t band = 0;
        if (std::isfinite(price)) {
            while (band < thresholds.size() && !(price < thresholds[band])) ++band;
        }
        return ticks[band < ticks.size() ? band : ticks.size() - 1];
    }
    // The smallest tick of the table, NaN when there is no table: the one
    // grid every band's prices lie on when each tick is a whole multiple of it.
    double finest_tick() const noexcept {
        if (ticks.empty()) return std::numeric_limits<double>::quiet_NaN();
        double finest = ticks.front();
        for (const double tick : ticks) {
            if (tick < finest) finest = tick;
        }
        return finest;
    }
    // Folds the table into a state hash sink (its `s`, `u` and `d`). An empty
    // table folds nothing, so a run without one hashes as it did before.
    template <class Sink> void hash_into(Sink& sink) const {
        if (ticks.empty()) return;
        sink.s("pineforge-price-tick-table/v1");
        sink.u(thresholds.size());
        for (const double threshold : thresholds) sink.d(threshold);
        sink.u(ticks.size());
        for (const double tick : ticks) sink.d(tick);
    }
};

// The chart clock reads local trading hours from session. The session kind
// describes which hours the host selected without changing the clock.
struct SymInfo {
    std::string ticker = "UNKNOWN";
    std::string tickerid = "UNKNOWN";
    std::string currency = "USD";
    std::string basecurrency = "";
    std::string type = "crypto";
    std::string timezone = "UTC";
    std::string session = "24x7";
    std::string volumetype = "base";
    std::string description = "";
    std::string country;
    SessionCorrections session_corrections;  // A date names the trading day whose last part ends
    SessionHolidays session_holidays;        // on it, or before it on a date the hours leave out.
    double mintick = 0.01;
    double pointvalue = 1.0;
    // A declared quantity step takes precedence over a minimum contract.
    // Zero leaves the run to use the machine unit.
    double qty_step = 0.0;
    PriceTickTable tick_table;  // Optional rounding bands leave the declared tick unchanged.
    std::string session_kind = "regular";
    std::string regular_hours;   // The hours of the "regular" kind; empty when not given.
    std::string extended_hours;  // The hours of the "extended" kind; empty when not given.
    double finest_tick() const noexcept {
        return tick_table.empty() ? mintick : tick_table.finest_tick();
    }
};

namespace detail {
// A caller can supply the default itself. The value alone cannot tell us that.
struct SuppliedSymbolFacts {
    bool session = false;
    bool timezone = false;
    bool mintick = false;
    bool pointvalue = false;
    bool currency = false;
    bool session_kind = false;
};

// A text of the symbol's record by the name that callers use: its member and
// the name of its setting. Both are null for a number, for a list and for a
// name that the record doesn't have.
inline std::pair<std::string SymInfo::*, const char*> symbol_text(std::string_view name) {
    using Code = DiagnosticCode;
    switch (input_code(name)) {
    case Code::kind: return {&SymInfo::type, "instrument_type"};
    case Code::symbol_name: return {&SymInfo::ticker, "ticker"};
    case Code::symbol_id: return {&SymInfo::tickerid, "tickerid"};
    case Code::denomination: return {&SymInfo::currency, "currency"};
    case Code::base_denomination: return {&SymInfo::basecurrency, "basecurrency"};
    case Code::summary: return {&SymInfo::description, "description"};
    case Code::country: return {&SymInfo::country, "country"};
    case Code::quantity_kind: return {&SymInfo::volumetype, "volumetype"};
    case Code::session_kind: return {&SymInfo::session_kind, "session_kind"};
    default: break;
    }
    // These names are no setting codes.
    if (name == "timezone") return {&SymInfo::timezone, "instrument_timezone"};
    if (name == "session") return {&SymInfo::session, "session"};
    if (name == "regular_hours") return {&SymInfo::regular_hours, "regular_hours"};
    if (name == "extended_hours") return {&SymInfo::extended_hours, "extended_hours"};
    return {};
}
} // namespace detail

// Value-owned runtime input transport shared by the public rich run overload
// and the generic native pre-begin provider.  It contains no frontend policy.
using InputsMap = std::unordered_map<std::string, std::string>;

// The C++ subclass contract is internal, unlike pineforge.h's stable C ABI.
// Changing its layout or vtable requires all generated/native C++ objects to be rebuilt.
// v6 adds explicit owner-bound exit-leg activation and Pine placement evidence.
// Version the mangled class name so older headers' member offsets/vtable cannot
// silently bind out-of-line members of this different object layout.
inline namespace engine_script_run_v23 {
// The fold broker_state_hash() is built on: FNV-1a over a canonical byte
// spelling of each value (-0.0 folds as 0.0, every NaN as one quiet NaN, a
// string as its length then its bytes). It is a public, complete type because
// a host writes into it: NativeStrategyHost::hash_host_extension receives the sink
// the kernel has already folded its own broker state into, and whatever the
// host folds after that is part of every scalar, per-bar and stream hash of
// the run. Begin an extension with a domain tag of your own (`sink.s(...)`),
// then fold each durable value in a fixed order.
class BrokerStateHashSink {
public:
    uint64_t h = 1469598103934665603ULL;

    void bytes(const void* p, size_t n) {
        const unsigned char* c = static_cast<const unsigned char*>(p);
        for (size_t i = 0; i < n; ++i) { h ^= c[i]; h *= 1099511628211ULL; }
    }

    void d(double v) {
        if (v == 0.0) v = 0.0;
        if (v != v) v = std::numeric_limits<double>::quiet_NaN();
        bytes(&v, sizeof v);
    }
    void commission(order_action::CommissionBasis basis, double held) {
        // Keep the unit charge in the existing hash slot. Mix in the difference
        // between the original basis and the one these two facts imply. They
        // cancel for an intact lot whose unit charge reproduces the ticket.
        const double unit = order_action::commission_share(basis, 1.0);
        d(unit);
        const auto implied = order_action::commission_basis(unit * held, held);
        BrokerStateHashSink original, reconstructed;
        original.d(basis.amount); original.d(basis.count);
        reconstructed.d(implied.amount); reconstructed.d(implied.count);
        h ^= original.h ^ reconstructed.h;
    }
    void i(int64_t v) { bytes(&v, sizeof v); }
    void u(uint64_t v) { bytes(&v, sizeof v); }
    void b(bool v) { const unsigned char c = v ? 1 : 0; bytes(&c, 1); }
    void s(std::string_view v) { u(v.size()); bytes(v.data(), v.size()); }
    template <class K> auto s(const K& key) -> decltype(void(key.string())) { s(key.string()); }
};

// How a setting is kept that arrives while a run owns the settings: src/setting_edits.hpp.
struct SettingTarget;
class SettingEdits;

// Optional frontend projection interface retained for source compatibility.
// Broker dispatch itself is virtual on NativeStrategyHost and never discovers a
// host kind with RTTI.
class BrokerStateHashProvider {
public:
    virtual ~BrokerStateHashProvider() = default;
    virtual std::uint64_t broker_state_hash_projection() const = 0;
};

// The run's curve under the name of a field: a program reads its points like a list, and only
// the engine writes them. A program that keeps a curve of its own adds a point with
// `record_equity_point` or `store_equity_point` and changes one with `last_equity_point` or
// `replace_equity_point`.
class EquityCurve {
    friend class NativeStrategyHost;
    friend class StrategyReport;
    friend class NativeExecutionConsumer;
    using Points = std::vector<pf_equity_point_t>;
    mutable Points points_;
    // The run, while the list lacks the last points of the curve: those of quiet bars that are
    // over, and those of a flat book, which are all alike. Whoever reads the list has them put
    // there first. How many they are can be asked without that.
    mutable class NativeExecutionConsumer* owes_ = nullptr;

    [[gnu::noinline]] void make_owed() const noexcept;
    [[gnu::noinline]] std::size_t count_owed() const noexcept;
    // Is this next point like those of the flat book before it, so that the list can do
    // without it as well? If not, or if it had no room for all, they are put there ahead of it.
    bool owes_too(const pf_equity_point_t& point) const noexcept;
    const Points& made() const noexcept {
        if (owes_) make_owed();
        return points_;
    }

public:
    EquityCurve() = default;
    EquityCurve(const EquityCurve& other) : points_(other.made()) {}
    EquityCurve& operator=(const EquityCurve&) = delete;

    std::size_t size() const noexcept {
        const std::size_t owed = owes_ ? count_owed() : 0; // can put some into the list
        return points_.size() + owed;
    }
    std::size_t capacity() const noexcept { return points_.capacity(); }
    bool empty() const noexcept { return size() == 0; }
    const pf_equity_point_t* data() const noexcept { return made().data(); }
    const pf_equity_point_t& operator[](std::size_t at) const { return made()[at]; }
    const pf_equity_point_t& front() const { return made().front(); }
    const pf_equity_point_t& back() const { return made().back(); }
    Points::const_iterator begin() const noexcept { return made().begin(); }
    Points::const_iterator end() const noexcept { return made().end(); }
    operator const Points&() const noexcept { return made(); }
    void reserve(std::size_t points) { points_.reserve(points); } // room for a curve of its own
};

// A number of a run under the name of a field: `Ask`, a function of the part that holds it,
// works it out whenever somebody reads it. It turns into that number by itself, so
// `double drop = max_drawdown_;` is all a program writes. It can't be set and it can't be
// copied. Where a template has to guess the type, write `double(max_drawdown_)`.
template <auto Ask>
class RunValue;
template <class Engine, class Number, Number (Engine::*Ask)() const>
class alignas(Number) RunValue<Ask> {
    friend Engine;
    // How far it lies behind the start of the part that holds it. A copy asks itself.
    std::int32_t place_;

    explicit RunValue(const Engine* engine) noexcept
        : place_(static_cast<std::int32_t>(reinterpret_cast<const char*>(this)
                                           - reinterpret_cast<const char*>(engine))) {}
    RunValue(const RunValue&) = default;
    RunValue& operator=(const RunValue&) = default;

public:
    operator Number() const {
        const auto* self = reinterpret_cast<const char*>(this);
        return (reinterpret_cast<const Engine*>(self - place_)->*Ask)();
    }
};

/// The open position and its lots.
///
/// It is the first of the nine classes that a strategy is made of. Each keeps
/// one kind of state with the functions that need nothing else, and knows none
/// of the others. A NativeStrategyHost (native_host.hpp) stands on all of them,
/// in this order; whatever needs two of them, or asks a hook, is a function of
/// the host.
class StrategyPosition {
public:
    // --- Position-size extremes (strategy.max_contracts_held_*) ---
    double max_contracts_held_all() const { return max_contracts_held_all_; }
    double max_contracts_held_long() const { return max_contracts_held_long_; }
    double max_contracts_held_short() const { return max_contracts_held_short_; }

    // The live position's volume-weighted average entry price
    // (position_entry_price_; 0 when flat -- the engine keeps 0 there, the
    // C ABI reports NaN when flat), its cycle id (position_cycle_seq_; 0
    // when flat, a fresh nonzero id per open/reversal, kept across
    // same-direction adds) and its best price since it was opened: the
    // highest of a long, the lowest of a short (NaN when flat; the host's
    // trail_best_price()).
    double position_avg_price() const { return position_entry_price_; }
    int64_t position_cycle_seq() const { return position_cycle_seq_; }

protected:
    // --- Position state ---
    // @broker-state begin
    PositionSide position_side_ = PositionSide::FLAT;
    double position_entry_price_ = 0.0;   // volume-weighted average (for strategy calculations)
    int64_t position_entry_time_ = 0;
    // Position is FLAT until the first opening fill. The canonical accessor
    // ``signed_position_size`` already reads 0 when FLAT whatever this holds,
    // but the settlement and every host that reads position_qty_ directly
    // must see the same 0 on the first call of a run, so the default is 0
    // and the two reads stay aligned.
    double position_qty_ = 0.0;
    int position_entry_count_ = 0;  // number of entries in current direction (for pyramiding)
    int position_open_bar_ = -1;    // bar_index_ when position was opened (for exit delay)
    // Exact position-instance provenance for pending orders whose semantics
    // depend on the position cycle in which they were placed. A fresh open or
    // reversal gets a new nonzero id; same-direction pyramid adds retain it.
    int64_t position_cycle_seq_ = 0;
    int64_t next_position_cycle_seq_ = 1;
    detail::LotBook pyramid_entries_;  // individual entries for trade reporting

    uint64_t next_order_incarnation_ = 1;

    // --- Position-size extremes (strategy.max_contracts_held_*) ---
    double max_contracts_held_all_ = 0.0;
    double max_contracts_held_long_ = 0.0;
    double max_contracts_held_short_ = 0.0;

    // Monotonic cross-bar fill sequence counter, folded with the broker
    // state. The Pine adapter advances it (PineStrategyHost, one step per
    // applied broker instruction) and compares its placement fact
    // `signal_close_mc_fill_seq` against it in fill-time gates that cross the
    // bar boundary; the kernel only resets and folds it.
    uint64_t broker_fill_event_seq_ = 0;
    // @broker-state end

    // Host-installed excursion capability (RULING A48).  Transient run
    // wiring, not durable broker state: reset_run_state clears it and the
    // consumer reinstalls it once per run when the host declares ownership.
    LotExcursionHook lot_excursion_hook_;

    // Only opening or adding a lot can raise a position peak, or a cut of
    // units below zero, or one that leaves such a sum. Sample the resulting
    // book before another fill can reduce it, even at the same price.
    void update_equity_extremes() {
        double abs_qty = std::abs(position_qty_);
        if (position_side_ != PositionSide::FLAT) {
            // Units below zero can put the sum on the other side of its lots.
            const bool is_long = (position_side_ == PositionSide::LONG) == (position_qty_ > 0.0);
            if (abs_qty > max_contracts_held_all_) max_contracts_held_all_ = abs_qty;
            if (is_long && abs_qty > max_contracts_held_long_)
                max_contracts_held_long_ = abs_qty;
            if (!is_long && abs_qty > max_contracts_held_short_)
                max_contracts_held_short_ = abs_qty;
        }
    }

    // --- Open position trade accessors (strategy.opentrades.*) ---
    const PyramidEntry* open_trade_lot(int index) const {
        if (position_side_ == PositionSide::FLAT || index < 0
            || static_cast<std::size_t>(index) >= pyramid_entries_.size()) return nullptr;
        return &pyramid_entries_[static_cast<std::size_t>(index)];
    }
    std::string open_trade_direction(int idx) const {
        if (position_side_ == PositionSide::FLAT || idx < 0 || idx >= (int)pyramid_entries_.size()) return "";
        return (position_side_ == PositionSide::LONG) ? "long" : "short";
    }
    int open_trade_entry_bar_index(int idx) const;
    std::string open_trade_entry_comment(int idx) const;
    std::string open_trade_entry_id(int idx) const;
    void visit_open_trade_entry(int idx, report::TradeTextV1 field,
            const std::function<void(std::string_view)>& emit, std::size_t window) const;
    double open_trade_entry_price(int idx) const;
    int64_t open_trade_entry_time(int idx) const;
    double open_trade_size(int idx) const;

    std::string position_entry_name() const {
        if (position_side_ == PositionSide::FLAT || pyramid_entries_.empty()) return "";
        return pyramid_entries_.back().entry_id;
    }
};

/// The account: its first capital, its fees, its unit of quantity and its currency.
class StrategyAccount {
protected:
    // @broker-state begin
    // --- Strategy parameters (set from strategy() declaration) ---
    double initial_capital_ = 1000000.0;
    // Detached on bare native construction. Only the explicit Pine frontend
    // attachment can select its source-shape priority interpretation.
    CommissionType commission_type_ = CommissionType::PERCENT;
    double commission_value_ = 0.0;
    // What the open lots have paid at their entries. Where each lot carries its
    // fee, it is their sum in book order. Where the losses hold the fees, it
    // runs through the whole run: an opening adds its fee, a trade takes its
    // share out. The hash takes it where the lots don't add up to it.
    // Use the former tick's reserved double to preserve reader offsets.
    double open_entry_fee_total_ = 0.0;
    // Quantity declaration from metadata or the current run's symbol.
    double qty_step_ = 0.0;
    // Account-currency FX multiplier for every quote->account money path:
    // equity is denominated in the account currency and a position's notional
    // in the quote currency, so commission, P&L and the margin comparison
    // convert the notional at this rate (a Pine ``currency=currency.XXX``
    // that differs from the symbol's quote currency, e.g. currency.INR on a
    // USDT-quoted perp, is how the adapter comes to set it). The engine
    // otherwise assumes account == quote (FX 1.0). Injected via the syminfo metadata
    // channel (key "account_currency_fx"); defaults to 1.0 so every corpus
    // strategy (which never sets it) is byte-identical. A timestamped provider
    // may override it as bars advance; the configured scalar remains the
    // fallback before the provider's first effective point and across reruns.
    double account_currency_fx_ = 1.0;
    std::vector<int64_t> account_currency_fx_timestamps_;
    std::vector<double> account_currency_fx_rates_;
    // Whether a host explicitly supplied the scalar account_currency_fx_ above
    // (set_account_currency_fx_scalar, or the "account_currency_fx" metadata
    // key): a finite positive rate, 1.0 included. The default 1.0, and the 1.0
    // an invalid scalar restores, are the ledger's numeric fallback and not
    // host data: has_account_currency_fx_at() answers false for them, so the
    // source layer's currency conversions refuse instead of converting at a
    // rate nobody supplied. Configuration: it survives reruns, and nothing
    // derives it from a rate's value.
    bool account_currency_fx_scalar_supplied_ = false;
    // The scalar rate that the last run began with. Only the state's hash reads it.
    double account_currency_fx_broker_rate_ = 1.0;
    // @broker-state end

    // --- Lot-increment floors ---
    // Count whole steps from the decimal request.
    double apply_qty_step(double qty) const {
        if (qty_step_ <= 0.0 || !std::isfinite(qty) || qty <= 0.0) return qty;
        const double steps = order_action::asked_step_count(qty, qty_step_);
        return order_action::step_units(steps, qty_step_);
    }

    // A separate floor for a percent-derived exit leg: 50% of an on-grid
    // position is often exactly on-grid in real numbers but lands one ulp
    // below the grid ratio in doubles (2.7051/0.0001 = 27050.999999…), and a
    // plain floor would knock such a leg a FULL step down; the tolerance
    // (1e-6 of a step) sits far above double representation error at
    // realistic qty/step magnitudes yet far below any genuine sub-step
    // remainder. When the floor is a no-op the ORIGINAL double is returned:
    // reconstructing it as floor(...)*step lands one ulp away (0.3 ->
    // 0.30000000000000004), jitter that would leak into printed P&L.
    // As recorded on TradingView, with qty_step 0.0001 each leg of a
    // qty_percent=50/50 short bracket rounds down independently. A short
    // of 7.0003 splits into 3.5001 + 3.5001, leaving 0.0001 short open.
    // Neither leg gets the remainder. A leg for 30% of 1 already falls
    // on the grid, so it keeps its original value of 0.3.
    double apply_exit_qty_step(double qty) const {
        if (qty_step_ <= 0.0 || !std::isfinite(qty) || qty <= 0.0) return qty;
        const double floored = order_action::step_units(std::floor(qty / qty_step_ + 1e-6), qty_step_);
        return floored < qty ? floored : qty;
    }

    // Raw curve lookup. Which moment a price asks for is a setting of the run.
    double account_currency_fx_at(int64_t timestamp_ms) const {
        // With one rate for the whole run there is no time to look up.
        return account_currency_fx_timestamps_.empty()
            ? account_currency_fx_ : supplied_account_currency_fx_at(timestamp_ms);
    }
    // Until this moment that rate stays: the next point of the curve counts from there.
    // The last moment there is when none follows.
    int64_t account_currency_fx_until(int64_t timestamp_ms) const;
    // The same rate, looked up in the curve.
    double supplied_account_currency_fx_at(int64_t timestamp_ms) const;
};

/// What was set before the run: the instrument, the inputs, the timeframes, the switches.
class StrategySettings {
    friend class NativeStrategyHost;
    friend class NativeExecutionConsumer;

public:
    const std::string& chart_timezone() const { return chart_timezone_; }
    const PriceTickTable& price_tick_table() const { return syminfo_.tick_table; }
    // Returns the script's active timeframe string (e.g. "15" for 15-minute,
    // "D" for daily). Backs timeframe.main_period in generated Pine v6 code.
    const std::string& main_period() const { return script_tf_; }
    bool trace_enabled() const { return trace_enabled_; }
    const detail::ScratchTableConfig& scratch_table_config() const noexcept {
        return scratch_table_config_;
    }

protected:
    // @broker-state begin
    int64_t trade_start_time_ = std::numeric_limits<int64_t>::min();

    // --- SymInfo + Input injection ---
    SymInfo syminfo_;
    // Forced intrabar path order (ABI v4 live-runtime surface, task 4): 0
    // AUTO, 1 HIGH_FIRST, 2 LOW_FIRST. Any other value is refused by
    // set_path_order() -- this member is always one of {0,1,2}. Persistent
    // configuration -- reset_run_state() does not touch it. See
    // set_path_order(). No kernel path reads it: native-bound source hosts
    // project it into NativeRunSpec::path_order at begin, so the native
    // driver owns the active batch/stream path order.
    int path_order_mode_ = 0;
    // Chart's display timezone — separate from ``syminfo_.timezone`` (the
    // exchange TZ). Set by ``set_chart_timezone`` / the C ABI's
    // ``strategy_set_chart_timezone``. See the doc on ``set_chart_timezone``
    // for why these two TZ slots must NOT alias.
    std::string chart_timezone_;
    std::unordered_map<std::string, std::string> inputs_;

    // Injected symbol metadata (syminfo.shares_outstanding_*,
    // recommendations_*, target_price_*, pricescale, minmove, …). These
    // have no source in an OHLCV feed, so the engine returns na<double>()
    // unless a data feed pushes a value via ``set_syminfo_metadata``. Keyed
    // by the Pine member name (e.g. "shares_outstanding_total").
    std::unordered_map<std::string, double> syminfo_metadata_;
    // @broker-state end
    // Which facts of the symbol a caller has given. The marks stay with the
    // symbol across runs, and the state's hash doesn't read them.
    detail::SuppliedSymbolFacts supplied_symbol_facts_;

    // --- Bar magnifier state ---
    bool bar_magnifier_enabled_ = false;
    // When true, the intrabar path scales per-sub-bar sample count by
    // (sub_bar.volume / mean_sub_bar_volume) within each script bar — dense
    // tick approximation on high-volume sub-bars without real tick data.
    // The flag reaches the host as NativeBeginArgs::magnifier_volume_weighted;
    // a host that projects the magnifier into the run's IntrabarPath carries
    // it as that path's volume_weighted, which the execution consumer's
    // deliver_intrabar_script samples by (sample_price_path_volume_weighted).
    bool magnifier_volume_weighted_ = false;

    // --- Timeframe state ---
    std::string input_tf_;
    std::string script_tf_;

    // --- Runtime trace state ---
    // Gated by ``trace_enabled_`` (default false) so production strategies
    // pay zero cost; the validator flips it on per-strategy when it needs
    // engine-internal per-bar values for TV cross-referencing.
    //
    // ``trace_buffer_`` is a sequence of POD records (no string allocs
    // per call); each entry holds a ``name_id`` indexing into
    // ``trace_names_``, which is the unique-name table built by
    // ``intern_trace_name``. Short labels may hit the bounded front index.
    bool trace_enabled_ = false;

    // Input injection helpers for generated code
    double get_input_double(const std::string& key, double default_val) const;
    int get_input_int(const std::string& key, int default_val) const;
    int64_t get_input_int64(const std::string& key, int64_t default_val) const;
    bool get_input_bool(const std::string& key, bool default_val) const;
    std::string get_input_string(const std::string& key, const std::string& default_val) const;
    void visit_input_string(const std::string& key, std::string_view default_val,
            const std::function<void(std::string_view)>& emit, std::size_t window) const;

    // syminfo.* fundamental/exchange metadata that has no OHLCV source.
    // Returns the value injected via ``set_syminfo_metadata`` for ``key``,
    // or na<double>() when none was injected. Codegen routes the
    // na-by-default SYMINFO_MEMBER_MAP double fields here.
    double get_syminfo_metadata(const std::string& key) const {
        auto it = syminfo_metadata_.find(key);
        return it != syminfo_metadata_.end() ? it->second : na<double>();
    }
    // The text declared for ``key``, or na<std::string>() where the symbol's
    // record has none. A host that keeps further texts answers for them, too.
    std::string get_syminfo_text(const std::string& key) const {
        const auto text = detail::symbol_text(key).first;
        return text ? syminfo_.*text : na<std::string>();
    }

    order_machine::RunGrid symbol_grid(double tick, double step) const {
        return order_machine::fill_run_grid(tick, step, get_syminfo_metadata("pricescale"),
                                            get_syminfo_metadata("minmove"));
    }

    detail::SuppliedSymbolFacts supplied_symbol_facts() const {
        auto facts = supplied_symbol_facts_;
        // Either count can be replaced. Use the current grid's inputs, with the same test as fill_run_grid.
        // A table of steps names none for a script: it has one at every price, today's.
        facts.mintick = facts.mintick
            || (order_machine::whole_price_count(get_syminfo_metadata("pricescale"))
                && order_machine::whole_price_count(get_syminfo_metadata("minmove")));
        return facts;
    }

    // --- Fill rounding helpers ---
    // Nearest-tick rounding, floor(price / mintick + 0.5) * mintick with NO
    // epsilon: a tie goes where the binary quotient puts it, never to a
    // decimal half-up rule.
    //
    // Calibration record (finding-446): TradingView's NASDAQ:US_EQ_A and
    // OANDA:EURUSD series carry sub-tick prints (x.xx5 and a few 4-dp
    // values), and every fill taken at one of those RAW BAR PRICES is
    // exactly this function of it: 24,582 /
    // 24,582 half-cent US_EQ_A closes (22,122 rounded up, 2,460 rounded DOWN
    // because the binary quotient lands just under the midpoint —
    // synthetic 35.035 / 0.01 = 3503.4999999999995 -> 35.03, while
    // 25.005 / 0.01 = 2500.5 -> 25.01) and 142,938 / 142,938 EURUSD
    // fills at tick 1e-5. Any epsilon nudge (floor(r + 0.5 + 1e-6)) or a
    // decimal half-up rule forces every binary midpoint up and breaks the
    // 2,460 down cases. For r >= 1 the form below is bit-identical to
    // std::round(r) (adding 0.5 is exact inside one binade), so the legacy
    // std::round shape was already the right function; it is spelled out so
    // the code reads as the census formula it was fitted to.
    // Money is not rounded here at all. Whether an account rounds it is a
    // value of the run (NativeRunSpec::ten_digit_money).
    // Issue 1189: select the band before rounding, even at a band boundary.
    double price_tick_at(double price) const {
        return syminfo_.tick_table.empty() ? syminfo_.mintick
                                           : syminfo_.tick_table.tick_at(price);
    }
    double round_to_mintick(double price) const {
        return order_action::nearest_tick(price, price_tick_at(price), 0).mark;
    }

    // A fill taken AT A RAW BAR PRICE — a market fill at a bar point (the
    // close, or the next open), a resting stop/limit the open gapped
    // through, a stop-limit whose limit is already marketable at an OHLC
    // path point, a liquidation slice at the open or adverse extreme — books
    // the raw print rounded to the NEAREST tick and only then carries
    // slippage ticks. The FEED is never quantized (indicators consume the raw
    // sub-tick values); only the fill is on-tick. The directional snap
    // (native_matching::grid_round_directional, src/native_matching.hpp) is
    // reserved for COMPUTED stop / limit LEVELS that fall between ticks;
    // applying it to a raw bar price was the finding-432/446 defect (sells
    // floored, buys ceiled — 43 US_EQ_A slugs off by one tick). The result is
    // on-tick, so the matcher's directional snap downstream is an identity
    // on it (its ladder-exactness test absorbs the n*tick/tick FP residue).
    double bar_fill_price(double raw_bar_price) const {
        return round_to_mintick(raw_bar_price);
    }

    // The nearest-tick grid point of a price (the finding-446 formula),
    // materialized as k / (1/mintick) when 1/mintick is integral (every
    // decimal tick) — the double a decimal literal on that tick parses to,
    // so an on-grid level compares EQUAL to a quantized price bit-for-bit
    // (14.04 vs k*0.01 = 14.040000000000001 would not). Non-decimal ticks
    // fall back to k*mintick.
    //
    // The Pine adapter tests resting stops and limits against bar prices
    // rounded to the tick. A native host declares the price grid in its
    // run specification. This helper preserves the rounding used by
    // the existing comparison. Calibration record
    // (NYSE:US_EQ_B 1D tapes; synthetic prices here): sell-stops
    // 25.04624 / 25.0451 / 25.0449 /
    // 25.045 skip a bar (low 25.045 -> 25.05) and fill later at 25.04 while
    // 25.3449 fills at a low of 25.3448 -> 25.34; buy-stops fill on the high
    // rounded to NEAREST (26.0351 -> 26.04; 25.225 skips a 25.2202 high); the
    // open is quantized too (synthetic 35.036 over a 35.035 open fills at 35.03); the
    // exit-limit, entry-stop / -limit and order-stop tapes reproduce, and
    // stopround-ohlc-0/1 show the prints themselves are raw, so the
    // quantization is the broker's. Trail legs, stop-limit entries and the
    // after-close / fill-recalculation cursors were not pinned and stay raw.
    double tick_grid_price(double price) const {
        return internal::nearest_grid_price(price, price_tick_at(price));
    }
    // The tick's decimal places describe its spelling, never its grid.
    int price_grid_decimals() const {
        if (!internal::PriceGrid{syminfo_.mintick}.active()) return -1;
        const int places = order_action::SizeDecimal(syminfo_.mintick).decimal_places();
        return places <= 10 ? places : -1;
    }

    // Whether a requested bar ends with its last input when that comes before the
    // usual close, by the kind of the symbol.
    bool data_end_days() const noexcept;
    // Whether the hours leave no close between two days, as 1700-1700 does. On the grid of
    // a chart no requested bar ends early there, whatever the kind of the symbol.
    bool days_meet() const;

    // Begin-only source binder input. Backends copy the owner, not this
    // reference; no byte pointer is exposed to a strategy or a hot callback.
    const std::shared_ptr<detail::ScratchSlab>& scratch_tables_for_run() const noexcept {
        return scratch_table_run_.slab;
    }

private:
    // The run spec's quantity tolerance (NativeRunSpec::quantity_tolerance),
    // 0 when the run declares none, which keeps the settlement exact. The FIFO
    // close walk and the opening beside a surviving book read it
    // (src/engine_execution.cpp); the execution consumer, a friend, projects
    // it from the spec at every begin, and the spec digest folds the spec's
    // value. Private, so no host writes it (the representable-quantity refusal change).
    double native_quantity_tolerance_ = 0.0;

    // Physical scratch policy and run ownership, independent of the report
    // sink. Neither participates in trading decisions or durable hash leaves;
    // the logical tables keep their existing folds. Copies retain only policy.
    detail::ScratchTableConfig scratch_table_config_{};
    struct ScratchTableRun {
        std::shared_ptr<detail::ScratchSlab> slab;
        ScratchTableRun() = default;
        ScratchTableRun(const ScratchTableRun&) noexcept {}
        ScratchTableRun& operator=(const ScratchTableRun& other) noexcept {
            if (this != &other) slab.reset();
            return *this;
        }
        ScratchTableRun(ScratchTableRun&&) noexcept = default;
        ScratchTableRun& operator=(ScratchTableRun&&) noexcept = default;
    };
    ScratchTableRun scratch_table_run_;
    void prepare_scratch_table_run(const detail::ScratchTableConfig& config, std::uint64_t live_order_ids_limit);
};

/// Where the run stands: the bar it calculates and the chart's days.
class StrategyClock {
public:
    // Whether the last run built the chart symbol's native daily partition
    // (an intraday chart with a native "D" feed installed).
    bool chart_day_partition_installed() const {
        return !chart_day_partition_.empty();
    }

protected:
    // @broker-state begin
    // --- Runtime state ---
    Bar current_bar_{};
    int bar_index_ = 0;
    // @broker-state end

    // Session-day facts are the native decision context's
    // (NativeDecisionContext::in_session and its neighbours, market_driver.hpp);
    // a host that keeps flags of its own stores them itself.
    // Cached internal::tf_to_clock_seconds(script_tf_). Refresh immediately after
    // every assignment to script_tf_ (the one writer is the Pine host's
    // scheduler_name_timeframes). Avoids a string parse per read.
    int script_tf_seconds_ = 0;
    int64_t prev_bar_timestamp_ = 0;

    // The chart symbol's own daily partition, built per run from the native
    // "D" feed's stamps on an intraday chart (prepare_chart_day_partition)
    // and installed for the run's bar loop (NativeDayPartitionScope) so the
    // chart-level D consumers -- time("D") / time_close("D"),
    // timeframe.change("1D"), ta.change(time("D")), ta.vwap's daily anchor --
    // read TradingView's trade-date daily bars (timeframe.hpp). Empty on a
    // run without the feed or on a calendar chart: every rule nominal.
    NativeDayPartition chart_day_partition_;
    // Scheduled trading days {open, exclusive close}, sorted and disjoint.
    // They date requests and distinguish a closed day from a missing print.
    SessionDates daily_stamp_calendar_;

    // --- Time/date extraction from bar timestamp ---
    // These helpers read the current bar's timestamp in UTC, the engine's
    // storage timezone. They cache the result for that timestamp.
    //
    // Pine's bare ``hour``, ``minute`` and ``dayofweek`` use the symbol's
    // exchange timezone. Generated code calls the corresponding helpers
    // in session_time.hpp. For example, ``hour`` becomes
    // ``pine_hour(current_bar_.timestamp, syminfo_.timezone)``.
    // The chart's display timezone affects neither reading.
    struct BarTime {
        int year, month, dayofmonth, hour, minute, second, dayofweek, weekofyear;

        static BarTime from_tm(const std::tm& fields) {
            // As in ISO 8601, week one is the one with the year's first Thursday.
            const int week = iso_week_of_year(fields);
            return {fields.tm_year + 1900, fields.tm_mon + 1, fields.tm_mday,
                    fields.tm_hour, fields.tm_min, fields.tm_sec, fields.tm_wday + 1, week};
        }
    };

    // Single-entry memo: generated scripts commonly read several time
    // components per bar (hour + minute + dayofweek); decompose once per
    // distinct bar timestamp instead of per accessor. Keyed on the raw
    // timestamp, so no per-run invalidation is needed (same ts -> same
    // UTC decomposition, run-independent).
    mutable int64_t bar_time_memo_ts_ = std::numeric_limits<int64_t>::min();
    mutable BarTime bar_time_memo_{};

    BarTime _decompose_bar_time() const {
        if (current_bar_.timestamp == bar_time_memo_ts_) return bar_time_memo_;
        time_t secs = (time_t)(current_bar_.timestamp / 1000);
        struct tm tm_buf;
        gmtime_r(&secs, &tm_buf);
        const BarTime bt = BarTime::from_tm(tm_buf);
        bar_time_memo_ts_ = current_bar_.timestamp;
        bar_time_memo_ = bt;
        return bt;
    }

    // The components of _decompose_bar_time(), one accessor each (UTC).
    int _bar_hour() const { return _decompose_bar_time().hour; }
    int _bar_minute() const { return _decompose_bar_time().minute; }
    int _bar_second() const { return _decompose_bar_time().second; }
    int _bar_dayofmonth() const { return _decompose_bar_time().dayofmonth; }
    int _bar_dayofweek() const { return _decompose_bar_time().dayofweek; }
    int _bar_month() const { return _decompose_bar_time().month; }
    int _bar_year() const { return _decompose_bar_time().year; }
    int _bar_weekofyear() const { return _decompose_bar_time().weekofyear; }
};

/// The closed trades, their sums, and the account they were traded in.
class StrategyTrades {
public:
    int trade_count() const { return (int)trades_.size(); }
    Trade get_trade(int i) const { return trades_.read(static_cast<std::size_t>(i)); }
    // The same closed rows under the `closed_trade_*` name a host reads them
    // by (RP6). The per-field `closed_trade_*` family below stays protected
    // Pine plumbing: one owning row value answers all of it, and a host
    // that owns its report needs the row, not twenty wrappers. Range-end
    // report rows are NOT here — report_trade_count() / get_report_trade()
    // span both spaces. Index against closed_trade_count(); reads below
    // base refuse with engine_invariant only on an admitted retiring sink run.
    std::size_t closed_trade_count() const noexcept { return trades_.size(); }
    Trade closed_trade(std::size_t i) const { return trades_.read(i); }
    // Newest first, preserving global indices across resident and external
    // rows. Start at closed_trade_count(); crossing a retired base refuses.
    bool previous_closed_trade(std::size_t& cursor, Trade& value) const {
        return trades_.previous(cursor, value);
    }
    // The REPORT's row space: trades_ followed by range_end_trades_, in the
    // order fill_trades_section lays pf_report_t::trades out. trade_count()
    // / get_trade() stay the Pine-visible closed trades (strategy.closedtrades
    // never sees a range-end row); the report-indexed C ABI accessors
    // (strategy_closed_trade_entry_incarnation) must index THIS space, or
    // every range-end row reads as index-out-of-range (round-4b F3).
    int report_trade_count() const {
        return (int)(trades_.size() + range_end_trades_.size());
    }
    // Why a report row closed, from the row's own recorded facts; the report
    // index form (closed_trade_close_cause) adds the row-space bounds. Kept
    // together so a caller holding a row value does not need a reference into
    // the row space.
    static int classify_report_close_cause(const Trade& row);

    // --- Even-trade count (strategy.eventrades) ---
    int eventrades() const { return eventrades_count_; }

    double raw_net_profit_sum() const noexcept { return net_profit(); }

protected:
    // @broker-state begin
    TradeLedger trades_;
    // Report-only rows for a position still open when the feed ends, produced
    // by NativeExecutionConsumer::record_open_position_report_rows when the
    // spec asks for them (NativeRunSpec::report_open_position_at_end). They
    // are merged behind trades_ by fill_trades_section and never enter
    // trades_, the realized sums, or the live position (a stream continues it).
    // R12: the source stores only the terminal mark; see OpenReportRowSource.
    // The host gives it its own lots to read.
    OpenReportRowSource range_end_trades_;

    // --- Cached trade metrics (updated incrementally by append_closed_trade) ---
    // Signed account postings and their net. The ledger keeps the row shares.
    double net_profit_sum_ = 0.0;
    double gross_profit_sum_ = 0.0;
    double gross_loss_sum_ = 0.0;
    // The counts are those of the ledger's rows. They can be read but not set.
    int won_trades() const { return static_cast<int>(trades_.percent_fold().win_count); }
    int lost_trades() const { return static_cast<int>(trades_.percent_fold().loss_count); }
    int even_trades() const { return static_cast<int>(even_rows(trades_.percent_fold())); }
    static std::size_t even_rows(const TradeLedger::PercentFold& rows) {
        return rows.all_count - rows.win_count - rows.loss_count;
    }
    // Throws if one of the counts would no longer fit an int with so many more rows.
    void check_closed_counts(std::size_t wins, std::size_t losses, std::size_t evens) const {
        const auto& rows = trades_.percent_fold();
        constexpr std::size_t most = std::numeric_limits<int>::max();
        if (rows.all_count + wins + losses + evens <= most) return;
        if (rows.win_count + wins > most || rows.loss_count + losses > most
            || even_rows(rows) + evens > most)
            throw std::overflow_error("closed trade counter exhausted");
    }
    using WonTrades = RunValue<&StrategyTrades::won_trades>;
    using LostTrades = RunValue<&StrategyTrades::lost_trades>;
    using EvenTrades = RunValue<&StrategyTrades::even_trades>;
    WonTrades win_trades_count_{this};
    LostTrades loss_trades_count_{this};

    // --- Even-trade counter (strategy.eventrades) ---
    EvenTrades eventrades_count_{this};
    // @broker-state end

    // The account that prices this run's orders, and the machine that holds its lots. A result the
    // host books itself is posted to that account too. Bind both again when the run gets others.
    // `leads`: the account can be some fills ahead of the list of trades, which gets them behind their
    // round. `even_at_zero`: the report shows no profit for a trade that closed at 0 exactly.
    void bind_trade_account(order_machine::Account& account, const order_machine::Machine& book,
                            bool leads = false, bool even_at_zero = false) noexcept;
    void unbind_trade_account(order_machine::Account& account) noexcept;
    const order_machine::Account* trade_account() const noexcept;
    bool account_leads() const noexcept;
    // How that account works with its money and its sizes. Without one, money is
    // rounded to ten digits.
    order_action::Arithmetic arithmetic() const noexcept;
    // Whether that account's losses hold what the open lots have paid at their entries,
    // as they do in ten digits. Otherwise each lot carries its fee until it closes.
    bool losses_hold_open_fees() const noexcept;
    // There is no machine before the first run.
    const order_machine::Machine* trade_book() const noexcept;
    // The closed rows from record_close_trade, never more than the list still holds.
    std::size_t direct_trade_count() const noexcept {
        const auto direct = trades_.state_.front().direct_trades;
        return direct == 0 ? 0 : std::min(direct, trades_.size());
    }
    // Whether a program has given a closed row another profit. The report then adds up
    // its rows as they stand; what a program reads stays as its fills have left it.
    bool closed_profit_rewritten() const noexcept;
    // The fill at which the report's buying and holding starts.
    const metrics::FirstFill* first_fill() const;

    double open_entry_commission(const PyramidEntry& pe) const {
        return allocated_entry_commission(pe, pe.qty);
    }

    // Add paid entry charges in book order.
    double open_entry_fees(const detail::LotBook& lots) const {
        double paid = 0.0;
        for (const auto& lot : lots.raw()) paid += open_entry_commission(lot);
        return paid;
    }

    double allocated_entry_commission(const PyramidEntry& pe, double units) const {
        // A lot that nothing was taken from needs no arithmetic.
        return pe.pays_all(units) ? pe.entry_commission_paid : pe.entry_fee(units, arithmetic());
    }

    // --- Strategy variable accessors ---
    internal::ProfitSums closed_profit_sums() const noexcept {
        return {gross_profit_sum_, gross_loss_sum_, net_profit_sum_, arithmetic()};
    }
    void set_closed_profit_sums(internal::ProfitSums sums) noexcept {
        gross_profit_sum_ = sums.gains;
        gross_loss_sum_ = sums.losses;
        net_profit_sum_ = sums.net();
    }
    void add_closed_profit(double pnl);
    // Keep the sealed prefix strictly booked. A position still held enters
    // once, after resuming both signed totals.
    internal::ProfitSums report_closed_profit_sums() const;
    internal::ProfitSums read_profit_sums() const {
        return closed_profit_rewritten() ? closed_profit_sums() : report_closed_profit_sums();
    }
    // The closed trades and, where the rows of a position still held count
    // like closes, those rows: as the presented report lists them, or as
    // marked while there is none.
    internal::ProfitSums counted_profit_sums(const ReportC* presented = nullptr) const;
    int uncounted_open_rows() const {
        return range_end_trades_.counted() ? 0 : static_cast<int>(range_end_trades_.size());
    }
    auto trade_list_fold() const { return trades_.percent_fold(); }
    double net_profit() const { return net_profit_sum_; }
    double gross_profit() const { return read_profit_sums().gains; }
    // Closed trades alone, and signed: below zero for losses. The report
    // states the amount.
    double gross_loss() const { return closed_profit_sums().losses; }
    double avg_trade() const {
        int n = (int)trades_.size();
        return (n > 0) ? (read_profit_sums().net() / (double)n) : 0.0;
    }
    const auto& trade_percent_totals() const { return trades_.percent_fold(); }
    double avg_trade_percent() const {
        // Includes sealed rows and excludes report-only range-end marks.
        const auto& fold = trade_percent_totals();
        return fold.all_count > 0
            ? fold.all_sum / static_cast<double>(fold.all_count)
            : 0.0;
    }
    double avg_winning_trade() const {
        return (win_trades_count_ > 0) ? (gross_profit() / (double)win_trades_count_) : 0.0;
    }
    double avg_losing_trade() const {
        return (loss_trades_count_ > 0) ? (read_profit_sums().losses / (double)loss_trades_count_) : 0.0;
    }
    double avg_winning_trade_percent() const {
        if (win_trades_count_ <= 0) return 0.0;
        const auto& fold = trade_percent_totals();
        // Membership follows the money P&L, not the percentage's sign.
        const auto count = fold.win_count;
        const auto sum = fold.win_sum;
        return count > 0
            ? sum / static_cast<double>(count) : 0.0;
    }
    double avg_losing_trade_percent() const {
        if (loss_trades_count_ <= 0) return 0.0;
        const auto& fold = trade_percent_totals();
        // Keep the sign of the stored losing percentages.
        const auto count = fold.loss_count;
        const auto sum = fold.loss_sum;
        return count > 0
            ? sum / static_cast<double>(count) : 0.0;
    }
    int count_wintrades() const { return win_trades_count_; }
    int count_losstrades() const { return loss_trades_count_; }

    // --- Trade history accessors (for strategy.closedtrades.*) ---
    std::optional<std::size_t> closed_trade_index(int index) const {
        if (index >= 0 && static_cast<std::size_t>(index) < trades_.size())
            return static_cast<std::size_t>(index);
        trades_.check_not_released();
        return std::nullopt;
    }
    // A closed trade's numbers as booked, or null for an index without one. The next read of
    // the trades may put another row there.
    using ClosedNumbers = TradeLedger::Numbers;
    const ClosedNumbers* closed_trade_numbers(int index) const { return trades_.numbers(index); }
    // A script may ask for every trade on every bar. So a row at hand is read without a call, and
    // the row that a walk over the trades comes to soon is sent for.
    [[gnu::always_inline]] bool closed_trade_at_hand(int index) const noexcept {
        return trades_.at_hand(static_cast<std::size_t>(index));
    }
    [[gnu::always_inline]] const ClosedNumbers& closed_numbers_at_hand(int index) const noexcept {
        const auto& row = trades_.row_at_hand(static_cast<std::size_t>(index));
        TradeLedger::send_for_next(&row.record);
        return row.record;
    }
    // One of these numbers, or `missing` for an index without a trade.
    template<auto Number, class T>
    T closed_trade_number(int index, T missing) const {
        if (closed_trade_at_hand(index)) return closed_numbers_at_hand(index).*Number;
        const auto* row = closed_trade_numbers(index);
        return row ? row->*Number : missing;
    }
    double closed_trade_profit(int index) const {
        return closed_trade_number<&ClosedNumbers::pnl>(index, 0.0);
    }
    double closed_trade_profit_percent(int idx) const {
        return closed_trade_number<&ClosedNumbers::pnl_pct>(idx, std::numeric_limits<double>::quiet_NaN());
    }
    double closed_trade_commission(int idx) const {
        return closed_trade_number<&ClosedNumbers::commission>(idx, std::numeric_limits<double>::quiet_NaN());
    }
    int closed_trade_entry_bar_index(int idx) const {
        return closed_trade_number<&ClosedNumbers::entry_bar_index>(idx, na<int>());
    }
    int closed_trade_exit_bar_index(int idx) const {
        return closed_trade_number<&ClosedNumbers::exit_bar_index>(idx, na<int>());
    }
    // A text of a closed trade, lent (lent_text.hpp). Of a row at hand it is `text`, where it lies.
    using ClosedText = TradeLedger::ReportText;
    [[gnu::always_inline]] bool closed_text_at_hand(int index, ClosedText field, std::string_view& text) const noexcept {
        if (!closed_trade_at_hand(index)) return false;
        const auto& row = trades_.row_at_hand(static_cast<std::size_t>(index));
        if (!row.strings_valid()) return false;
        TradeLedger::send_for_next(&row.generation);
        text = TradeLedger::text_in(row, field);
        return true;
    }
    LentText closed_trade_text(std::size_t row, ClosedText field) const { return trades_.lend(row, field); }
    std::string closed_trade_entry_comment(int idx) const {
        if (idx < 0 || idx >= (int)trades_.size()) return trades_.unavailable_read(std::string());
        return trades_.entry_comment_at(idx);
    }
    std::string closed_trade_exit_comment(int idx) const {
        if (idx < 0 || idx >= (int)trades_.size()) return trades_.unavailable_read(std::string());
        return trades_.exit_comment_at(idx);
    }
    std::string closed_trade_entry_id(int idx) const {
        if (idx < 0 || idx >= (int)trades_.size()) return trades_.unavailable_read(std::string());
        return trades_.entry_id_at(idx);
    }
    std::string closed_trade_exit_id(int idx) const {
        if (idx < 0 || idx >= (int)trades_.size()) return trades_.unavailable_read(std::string());
        return trades_.exit_id_at(idx);
    }
    uint64_t closed_trade_entry_incarnation(int idx) const {
        return closed_trade_number<&ClosedNumbers::entry_incarnation>(idx, uint64_t{0});
    }
    double closed_trade_entry_price(int idx) const {
        return closed_trade_number<&ClosedNumbers::entry_price>(idx, std::numeric_limits<double>::quiet_NaN());
    }
    double closed_trade_exit_price(int idx) const {
        return closed_trade_number<&ClosedNumbers::exit_price>(idx, std::numeric_limits<double>::quiet_NaN());
    }
    int64_t closed_trade_entry_time(int idx) const {
        return closed_trade_number<&ClosedNumbers::entry_time>(idx, int64_t{0});
    }
    int64_t closed_trade_exit_time(int idx) const {
        return closed_trade_number<&ClosedNumbers::exit_time>(idx, int64_t{0});
    }
    double closed_trade_size(int idx) const {
        const auto* row = closed_trade_numbers(idx);
        if (!row) return std::numeric_limits<double>::quiet_NaN();
        return row->close.is_long ? row->qty : -row->qty;
    }
    double closed_trade_max_runup(int idx) const {
        return closed_trade_number<&ClosedNumbers::max_runup>(idx, 0.0);
    }
    double closed_trade_max_drawdown(int idx) const {
        return closed_trade_number<&ClosedNumbers::max_drawdown>(idx, 0.0);
    }

    // --- Direction accessors ---
    std::string closed_trade_direction(int idx) const {
        if (idx < 0 || idx >= (int)trades_.size()) { trades_.check_not_released(); return {}; }
        return trades_.is_long_at(idx) ? "long" : "short";
    }
    std::unique_ptr<report::TradeSourceV1> closed_text_source() const {
        return trades_.retained_trade_source();
    }

    // In-place closed-trade text comparisons (see TradeLedger::*_matches): an
    // invalid index compares as the empty string, as the owning getters return.
    bool closed_trade_entry_id_equals(int idx, std::string_view rhs) const {
        return trades_.entry_id_matches(idx, rhs);

    }
    bool closed_trade_exit_id_equals(int idx, std::string_view rhs) const {
        return trades_.exit_id_matches(idx, rhs);

    }
    bool closed_trade_entry_comment_equals(int idx, std::string_view rhs) const {
        return trades_.entry_comment_matches(idx, rhs);

    }
    bool closed_trade_exit_comment_equals(int idx, std::string_view rhs) const {
        return trades_.exit_comment_matches(idx, rhs);

    }
};

/// The report: the curve and its extremes, the figures, the trace, and the file
/// that takes them while the run goes on.
class StrategyReport {
    friend class NativeStrategyHost;
    friend class NativeExecutionConsumer;

public:
    ReportMode equity_report_mode() const {
        return active_equity_report_mode_;
    }
    // Frozen presented first pass from the latest equity-metric assembly.
    // The envelope copies its count with captured=0/external=0. No curve
    // pointer is exposed. A pending second pass cannot certify completion.
    const metrics::EquityFoldSnapshot* equity_summary_snapshot() const {
        return summary_equity_snapshot_valid_ ? &summary_equity_snapshot_ : nullptr;
    }
    bool equity_summary_ratios_ready() const { return summary_equity_ratios_ready_; }
    bool install_equity_ratio_result(const metrics::EquityRatioResult& result) {
        if (!summary_equity_snapshot_valid_ || !result.matches(summary_equity_snapshot_))
            return false;
        summary_equity_ratios_ = result;
        summary_equity_ratios_ready_ = true;
        return true;
    }
    // ABI v4 live-runtime surface (task 9): total SCRIPT bars dispatched by
    // the most recent run() (mirrors pf_report_t::script_bars_processed,
    // engine_report.cpp), including the stream warmup leg and every
    // realtime tick-driven bar after strategy_stream_begin.
    int64_t script_bars_processed() const { return diag_script_bars_processed_; }
    bool trade_history_streamable() const { return report_sink_state_.trade_history_streamable; }

protected:
    // @broker-state begin
    // --- Equity extremes for max_drawdown / max_runup ---
    // Taken from the equity at the bar's close, or at every look where the run
    // asks for it; a new peak moves the low up to it. A host with its own
    // account looks takes them at lot changes and halts. They can be read but
    // not set: the points the kernel records wait until somebody asks.
    double equity_peak() const { take_points(); return taken_.peak; }
    double equity_low() const { take_points(); return taken_.low; }
    double largest_drawdown() const { return equity_extremes().drawdown; }
    double largest_runup() const { return equity_extremes().runup; }
    double largest_drawdown_pct() const { return equity_extremes().drawdown_pct; }
    double largest_runup_pct() const { return equity_extremes().runup_pct; }
    using EquityPeak = RunValue<&StrategyReport::equity_peak>;
    using EquityLow = RunValue<&StrategyReport::equity_low>;
    using LargestDrawdown = RunValue<&StrategyReport::largest_drawdown>;
    using LargestRunup = RunValue<&StrategyReport::largest_runup>;
    using LargestDrawdownPercent = RunValue<&StrategyReport::largest_drawdown_pct>;
    using LargestRunupPercent = RunValue<&StrategyReport::largest_runup_pct>;
    EquityPeak max_equity_{this};         // peak in force
    LargestDrawdown max_drawdown_{this};  // maximum drawdown (positive number)
    LargestRunup max_runup_{this};        // maximum runup (positive number)
    EquityLow min_equity_{this};          // low in force

    // --- Per-script-bar equity curve (metrics + pf_report_t exposure) ---
    // SUMMARY_ONLY uses exactly one editable point; the fixed prefix lives
    // outside the broker-state region below.
    EquityCurve equity_curve_;
    int64_t bars_in_market_ = 0;     // script bars with an open position at close

    // --- Per-script-bar broker-state hash recording (ABI v4 live-runtime
    // surface, task 6). Default off: empty vector, empty report array,
    // every historical run byte-identical to before this flag existed. See
    // set_broker_state_hash_recording() and broker_state_hash(). ---
    bool broker_state_hash_recording_ = false;
    std::vector<uint64_t> broker_state_hashes_;
    // @broker-state end

    // Output-only O1W state, deliberately outside the broker-state region.
    // Like equity_curve_, it never supplies an execution decision.
    ReportMode pending_equity_report_mode_ = ReportMode::FULL;
    ReportMode active_equity_report_mode_ = ReportMode::FULL;
    metrics::EquityMetricsFold summary_equity_fold_;
    mutable metrics::EquityFoldSnapshot summary_equity_snapshot_;
    mutable bool summary_equity_snapshot_valid_ = false;
    mutable bool summary_equity_ratios_ready_ = false;
    std::optional<metrics::EquityRatioResult> summary_equity_ratios_;
    // Strategies can read both percentage records during a calculation.
    // @broker-state begin
    LargestRunupPercent max_runup_pct_{this};
    LargestDrawdownPercent max_drawdown_pct_{this};
    // @broker-state end
    mutable double window_low_ = std::numeric_limits<double>::infinity();
    mutable double window_peak_ = 0.0;

    // Output-only streaming-ratio state, like the summary fold above: no broker decision
    // reads it and report policy must not change continuation hashes. The
    // fold witnesses its ordered FINAL points. Copies inherit preferences,
    // never another attempt's admission, provider, fold or receipt.
    struct MetricsStreamingStateV1 {
        metrics::MetricsStreamingConfigV1 configuration;
        metrics::MetricsStreamingConfigV1 prepared_configuration;
        metrics::MetricsStreamingConfigV1 run_configuration;
        metrics::MetricsExtentPlanV1 pending_plan;
        bool pending_plain = false, prepared = false;
        std::uint64_t pending_failed_plain_inputs = 0;
        bool active = false, plain = false, no_curve = false;
        std::int64_t points = 0;
        std::unique_ptr<metrics::StreamingEquityRatiosV1> fold;
        metrics::MetricsExtentReceiptV1 receipt;
        metrics::MetricsStreamingResultV1 result;
        bool receipt_final = false;
        MetricsStreamingStateV1() = default;
        MetricsStreamingStateV1(const MetricsStreamingStateV1& other) {
            configuration.streaming_sharpe = other.configuration.streaming_sharpe;
            configuration.metrics_needed = other.configuration.metrics_needed;
        }
        MetricsStreamingStateV1& operator=(const MetricsStreamingStateV1& other) {
            if (this != &other) *this = MetricsStreamingStateV1(other);
            return *this;
        }
        MetricsStreamingStateV1(MetricsStreamingStateV1&&) noexcept = default;
        MetricsStreamingStateV1& operator=(MetricsStreamingStateV1&&) noexcept = default;
    };
    mutable MetricsStreamingStateV1 metrics_streaming_;
    class MetricsStreamingAttemptV1 {
        StrategyReport& report_;
    public:
        explicit MetricsStreamingAttemptV1(StrategyReport& report) : report_(report) {}
        ~MetricsStreamingAttemptV1() {
            // A refused preflight also consumes the external attempt binding.
            // Construction inspects no plan/feed and changes no failure order.
            auto& s = report_.metrics_streaming_;
            s.pending_plain = s.prepared = false;
            s.pending_plan = {};
            s.pending_failed_plain_inputs = 0;
        }
        MetricsStreamingAttemptV1(const MetricsStreamingAttemptV1&) = delete;
        MetricsStreamingAttemptV1& operator=(const MetricsStreamingAttemptV1&) = delete;
    };

    // Continuation digest at the last script point, or a mark for it while a
    // KernelRecorded run lasts. Teardown moves the consumer into Completed and
    // would otherwise change the scalar relative to the recorded array; source
    // state is still folded live so post-run mutations remain visible.
    uint64_t last_script_continuation_hash_ = 0;
    bool last_script_continuation_valid_ = false;

    detail::OutputColumn<TraceEntryC> trace_buffer_;
    detail::TraceNames trace_names_;
    std::unordered_map<std::string, int32_t> trace_name_index_;

    int64_t diag_input_bars_processed_ = 0;
    int64_t diag_script_bars_processed_ = 0;
    int64_t diag_magnifier_sub_bars_processed_ = 0;
    int64_t diag_magnifier_sample_ticks_processed_ = 0;
    int diag_script_tf_ratio_ = 0;
    bool diag_needs_aggregation_ = false;

    // The account at a bar's close: what the open lots make at the chart's
    // mark, and the equity with it. A flat book has nothing to mark.
    struct ClosingValue {
        double open = 0.0, equity = 0.0;
    };
    // Everything that value is made of except the price. It stands until an order
    // fills or the rate changes, so the bars up to there can share one.
    struct ClosingMark {
        double average = 0.0, signed_units = 0.0, point_value = 1.0, rate = 1.0;
        double tick = 0.0, unit = 0.0;  // no tick: the account takes a price as it is
        double base = 0.0, fees = 0.0;  // capital with the closed results, and the open
                                        // lots' entry fees if they still have to come off
        bool held = false;

        // open_profit_at puts its price on the tick once more. Up to 2^50 ticks that
        // gives the same mark again, so only a larger price is asked twice.
        double mark(double price) const {
            if (!(tick > 0.0)) return price;
            const double once = order_action::nearest_tick(price, tick, 0, unit).mark;
            return std::abs(once) < 0x1p50 * tick ? once
                : order_action::nearest_tick(once, tick, 0, unit).mark;
        }
        ClosingValue at(double price) const {
            const double open = held ? order_machine::position_profit(
                average, mark(price), signed_units, point_value, rate) : 0.0;
            return {open, base + (open - fees)};
        }
    };
    pf_equity_point_t sample_equity_point(int64_t script_bar_ts, ClosingValue close);

    // Settled results already include both charges on the units sold.
    // Deduct only the opening charges still carried by the remaining lots.
    static double closed_money(double settled_balance, double outstanding) {
        return settled_balance - outstanding;
    }
    // The curve's last points can still wait to be taken into the extremes, and those of
    // quiet bars to be made. Whoever reads or moves the extremes takes them first, each as
    // fold_closing_equity would have done.
    void take_points() const noexcept {
        if (taken_.waiting || equity_curve_.owes_) take_waiting_points();
    }
    // For whoever writes into the list of points: those that wait are its last ones, and it has
    // to have them all. In a run without points only closes wait, and they are not in it.
    void take_rows() const noexcept {
        if (taken_.closes) return;
        take_points();
        equity_curve_.made();
    }
    metrics::EquityExtremes equity_extremes() const { take_points(); return taken_.best; }
    // The same without the points that still wait.
    const metrics::EquityExtremes& taken_extremes() const noexcept { return taken_.best; }
    // Puts all of them back to where they once stood.
    void keep_extremes(const metrics::EquityExtremes& best, double low, double peak) {
        if (taken_.closes || equity_curve_.owes_) take_waiting_points();
        taken_.best = best;
        taken_.low = low;
        taken_.peak = peak;
        taken_.waiting = 0;
    }
    void observe_equity(double settled_balance, double outstanding, double open) {
        const double closed = closed_money(settled_balance, outstanding);
        take_points();
        taken_.best.halt(closed, open, taken_.low, taken_.peak);
        if (std::isfinite(window_low_))
            report_sink_state_.equity_prefix.halt(closed, open, window_low_, window_peak_);
    }
    // Can a look with an open result between these two move one of the extremes?
    bool equity_moves(double settled_balance, double outstanding, double least, double most) const {
        const double closed = closed_money(settled_balance, outstanding);
        take_points();
        return !taken_.best.covers(closed, least, most, taken_.low, taken_.peak)
            || (std::isfinite(window_low_)
                && !report_sink_state_.equity_prefix.covers(closed, least, most, window_low_, window_peak_));
    }
    // Booked at a price of exactly zero, a lot shows the extremes the closed money alone. `no_fee`: it has
    // opened without one.
    void observe_lot(double settled_balance, double outstanding, double open, bool at_zero = false,
                     bool no_fee = false) {
        // The source account can be a whole round ahead of the host ledger.
        // Keep its own operands, including the charge on the surviving units.
        auto marks = curve_marks();
        marks.lot_equity = settled_balance + (open - outstanding);
        marks.lot_open = open;
        marks.pending = true;
        set_curve_marks(marks);
        const double closed = closed_money(settled_balance, outstanding);
        const double counted = at_zero ? 0.0 : open;
        const bool unmoved = no_fee && !at_zero;
        take_points();
        taken_.best.settle(closed, counted, taken_.low, taken_.peak, unmoved);
        if (std::isfinite(window_low_))
            report_sink_state_.equity_prefix.settle(closed, counted, window_low_, window_peak_, unmoved);
    }
    // Once per closing calculation, with the equity at the bar's close. The
    // curve's point of that calculation takes the same value.
    void fold_closing_equity(double equity);
    void take_equity(double equity) const noexcept {
        order_action::count_work(&order_action::TradeWork::running_values);
        if (moves_extremes(equity)) taken_.best.close(equity, taken_.low, taken_.peak);
        if (std::isfinite(window_low_))
            report_sink_state_.equity_prefix.close(equity, window_low_, window_peak_);
    }
    // Inside what the run has seen a value moves none of them.
    bool moves_extremes(double equity) const noexcept {
        return equity > taken_.peak || equity < taken_.low || taken_.peak - equity > taken_.best.drawdown
            || equity - taken_.low > taken_.best.runup;
    }
    void take_waiting_points() const noexcept;
    // The closes of so many bars, one behind the other, in a run without points.
    void take_closes(const Bar* bars, std::size_t count, const ClosingMark& mark) const noexcept;

    // One pending lot and the preceding point's independent closing mark.
    struct CurveMarks {
        double lot_equity = 0, lot_open = 0;
        double closing_equity = 0;
        bool pending = false, sampled_lot = false;
    };
    CurveMarks curve_marks() const;
    void set_curve_marks(const CurveMarks& marks) const;
    const double* closing_equity() const;

    // Whether the next point stays in the list and shows the equity at the close: the run
    // keeps every point, nobody streams them, and no lot waits to be sampled.
    bool point_stays() const {
        return active_equity_report_mode_ != ReportMode::SUMMARY_ONLY && !metrics_streaming_.no_curve
            && !report_sink_state_.writer && !report_sink_state_.equity_scratch
            && report_sink_state_.selected_released_extremes[3] == 0.0;
    }
    // Whether the next point is one more row and nothing else: the run keeps every
    // point, nobody folds or replays them, there is one already, and no lot waits to be
    // sampled. The list needs room for it; it never grows past the store's limit, so its
    // room is the store's too. With a report file the point before this one goes out,
    // unless a selected window picks the points or a recorded hash still waits for its row.
    // Points that the list lacks so far need room as well, which equity_rows_left counts.
    bool point_is_a_row() const {
        const auto& sink = report_sink_state_;
        const auto& list = equity_curve_.points_;
        return active_equity_report_mode_ != ReportMode::SUMMARY_ONLY && !metrics_streaming_.no_curve
            && !metrics_streaming_.fold
            && !(static_cast<std::uint32_t>(pending_equity_report_mode_) & report_replay_flag)
            && sink.selected_released_extremes[3] == 0.0 && !list.empty()
            && (sink.writer || sink.equity_scratch
                ? sink.writer && sink.equity_scratch && !sink.selected_equity_stream
                    && broker_state_hashes_.empty()
                : list.size() != list.capacity());
    }
    pf_equity_point_t& release_equity_row(); // prepare_equity_point for a plain row; returns its place

    // The last point stays editable until its successor is recorded. Sinks
    // using the kernel recorder keep only this tail. Other recorders retain
    // a write batch and address older points through recorded_equity_point.
    pf_equity_point_t* last_equity_point() noexcept;
    const pf_equity_point_t* last_equity_point() const noexcept;
    // Sink execution prefix, excluding the editable held point. A selected
    // prefix starts with its anchor and contains only released window points.
    // The returned descriptor is borrowed; observing flushes pending writes.
    metrics::ScratchCurveRegion report_sink_equity_scratch_region() const;
    const std::string& report_scratch_directory() const noexcept { return report_sink_state_.scratch_dir; }

    // A private configuration tag uses the existing pending scalar, never
    // object padding or a public recorder mode. The setter admits only the
    // three public values; begin strips the tag before activating the mode.
    // OFF hooks perform no registry lookup, lock, allocation or replay call.
    static constexpr std::uint32_t report_replay_flag = UINT32_C(0x80000000);
    ReportMode pending_equity_report_mode() const noexcept {
        return static_cast<ReportMode>(
            static_cast<std::uint32_t>(pending_equity_report_mode_) & ~report_replay_flag);
    }
    ReportMode with_report_replay_flag(ReportMode mode) const noexcept {
        return static_cast<ReportMode>(static_cast<std::uint32_t>(mode)
            | (static_cast<std::uint32_t>(pending_equity_report_mode_) & report_replay_flag));
    }
    report::ReportReplay* report_replay_state() const noexcept {
        if (!(static_cast<std::uint32_t>(pending_equity_report_mode_) & report_replay_flag))
            return nullptr;
        return find_report_replay();
    }
    report::ReportReplay* find_report_replay() const noexcept;

private:
    // Reporting configuration and run-local output ownership. Copies retain
    // configuration, never a writer, receipt, or an active-call barrier.
    struct ReportSinkState {
        bool enabled = false;
        bool trade_history_streamable = false;
        // A result file in blocks, and the mark `more` in its end. Its origin
        // stands behind the name in run_id, after the zero byte.
        bool blocks = false, more = false;
        int trade_totals_fd = -1; // borrowed report companion, indexed by global row
        std::string path, run_id, scratch_dir;
        int fd = -1; // borrowed stream; -1 selects the owned path writer
        std::uint64_t fd_device = 0;
        std::uint64_t fd_inode = 0;
        bool fd_identity_valid = false;
        std::uint32_t active_calls = 0;
        std::uint32_t stream_calls = 0;
        std::unique_ptr<report_sink::LineWriter> writer;
        // Shared ordinary/selected record-time curve. Selected capture moves
        // this owner to its immutable presentation snapshot.
        std::unique_ptr<report_sink::ScratchCurveWriter> equity_scratch;
        bool equity_tail_stored = false; // scratch includes the held tail
        pf_report_sink_receipt_v1 receipt{};
        pf_report_sink_summary_v1 summary{}; // report output, shares the sink hash waiver
        // The selected execution prefix is independent of curve retention.
        metrics::EquityExtremes equity_prefix;
        // Report cursor only, covered by report_sink_state_'s existing
        // broker-hash waiver. No execution decision reads it; copies reset it.
        std::int64_t output_base = 0;
        // Selected report validation only, under report_sink_state_'s output
        // waiver. Released FINAL points are latched here, never broker inputs.
        std::unique_ptr<report::SelectedReportStream> selected_equity_stream;
        // The four reserved report words now hold CurveMarks (engine_report.cpp).
        double selected_released_extremes[4]{};
        ReportSinkState();
        ~ReportSinkState();
        ReportSinkState(const ReportSinkState& other);
        ReportSinkState& operator=(const ReportSinkState& other);
        ReportSinkState(ReportSinkState&&) noexcept;
        ReportSinkState& operator=(ReportSinkState&&) noexcept;
    };
    // @broker-state begin
    mutable ReportSinkState report_sink_state_;
    // @broker-state end
    // Capture policy for reports built after it is set. Deliberately
    // outside the broker-state region: it changes no fill, fold, hash leaf or
    // continuation digest (two runs over the same input with different report
    // modes must hash identically), and reset_run_state leaves it in place
    // like the sink descriptor.
    ReportMode report_mode_ = ReportMode::FULL;

    class ReportSinkCallScope {
        ReportSinkState& state;
        bool stream;
    public:
        explicit ReportSinkCallScope(const StrategyReport& report, bool is_stream = false)
            : state(report.report_sink_state_), stream(is_stream) {
            ++state.active_calls;
            if (stream) ++state.stream_calls;
        }
        ~ReportSinkCallScope() {
            if (stream) --state.stream_calls;
            --state.active_calls;
        }
        ReportSinkCallScope(const ReportSinkCallScope&) = delete;
        ReportSinkCallScope& operator=(const ReportSinkCallScope&) = delete;
    };
    void release_report_scratch() noexcept;
    void stage_report_sink_equity_point(const pf_equity_point_t& point) const;
    void record_report_replay_close(std::size_t global);
    void write_report_replay_equity(const pf_equity_point_t& point) const;
    void write_report_replay_trade(std::size_t global, bool terminal) const;

    void reset_optional_sequence_witness();
    report_sequence::ReportMode optional_report_mode_ =
        report_sequence::ReportMode::LegacyArrays;
    // The sink writers and fill_report are const; the witness is the only
    // state they add, and no reader observes it as part of the run's report.
    mutable report_sequence::OptionalSequenceSummary sequence_witness_;
    mutable std::size_t sequence_hash_folded_ = 0;
    mutable std::uint64_t sequence_hash_folded_leaf_ = 0;
    mutable bool sequence_row_folded_ = false;
    report_sequence::SequenceWitness output_row_witness_base_;
    report_sequence::SequenceWitness output_event_row_witness_;

protected:
    // Down here, so that everything behind the curve keeps its place.
    // @broker-state begin
    double first_bar_open_ = std::numeric_limits<double>::quiet_NaN();  // fallback until a fill
    // @broker-state end

private:
    // What the run's extremes are, with the low and the peak in force. The last `waiting`
    // rows of the curve are not in them yet. In a run without points the closes of quiet bars
    // can still wait: then `closes` is the run, and `waiting` only says that something does.
    struct TakenPoints {
        metrics::EquityExtremes best;
        double low = 0.0, peak = 0.0;
        std::size_t waiting = 0;
        class NativeExecutionConsumer* closes = nullptr;
    };
    mutable TakenPoints taken_;
};

/// How far a stream has come, and the entries and exits it has reported.
class StrategyLive {
public:
    bool stream_is_realtime() const { return stream_phase_ == StreamPhase::REALTIME; }
    int stream_order_actions_len() const { return static_cast<int>(stream_order_actions_.size()); }
    pf_stream_order_action_t stream_order_action_view(std::size_t i) const {
        return stream_order_actions_.view(i);
    }
    // Return the caller's own copy of the action, including its id and comment.
    StreamOrderAction stream_order_action_at(int i) const {
        return stream_order_actions_.at(static_cast<size_t>(i));
    }
    void stream_order_actions_clear() { stream_order_actions_.clear(); }

protected:
    // --- Historical -> realtime stream lifecycle ---
    // stream_begin() executes the historical warmup through the normal run()
    // path exactly once, then the SAME broker, Pine series, TA and
    // timeframe-aggregator state goes on while normalized trades arrive.
    enum class StreamPhase { IDLE, REALTIME, ENDED };
    StreamPhase stream_phase_ = StreamPhase::IDLE;
    bool stream_warmup_mode_ = false;
    bool stream_observe_actions_ = false;
    uint64_t stream_action_sequence_ = 0;
    detail::StreamActions stream_order_actions_;

    bool accepts_account_currency_fx() const {
        return stream_phase_ != StreamPhase::REALTIME && !stream_warmup_mode_;
    }
};

/// The series that are asked for in other timeframes, and the feeds behind them.
class StrategyRequests {
    friend class NativeStrategyHost;
    friend class NativeExecutionConsumer;

public:
    bool native_security_feed_enabled() const {
        return !native_security_feeds_.empty();
    }
    // Per-run diagnostics: completed buckets that took a native bar, and
    // completed buckets of a fed timeframe that found none (kept aggregate).
    int64_t native_security_substitutions() const {
        return diag_native_security_substitutions_;
    }
    int64_t native_security_misses() const {
        return diag_native_security_misses_;
    }
    // Independent of legacy security_eval_states_: registering a context from
    // an evaluator never invalidates the registry a native pump is visiting.
    RuntimeContextService& runtime_contexts() noexcept { return runtime_contexts_; }
    const RuntimeContextService& runtime_contexts() const noexcept { return runtime_contexts_; }

protected:
    // --- request.security state ---
    struct SecurityEvalState {
        int sec_id = 0;
        std::string tf;
        TimeframeAggregator aggregator;
        Bar current_bar{};
        // Inputs observed for the current bucket, independent of history writes.
        int current_sub_bar_count = 0;
        int64_t feed_count = 0;
        int64_t eval_complete_count = 0;
        int64_t eval_partial_count = 0;
        // The requested bar of the latest dispatch_security_eval(), as its TA
        // members saw it (ta::bar_context()); -1 before the first. A replay of
        // the latest evaluation keeps the index.
        int64_t ta_bar_index = -1;
        double latest_close = na<double>(), previous_close = na<double>();  // that bar's, and the bar's before
        // Native higher-timeframe feed routing, rebuilt per run by
        // prepare_native_security_feeds(): the index into
        // native_security_feeds_ serving this state's requested timeframe
        // (-1: none, the aggregate stands), and that feed's bars keyed by
        // the label this state's aggregator stamps on the same bucket --
        // TimeframeAggregator::bar_label_ms of the native bar's covered
        // session instant -- so a completed bucket finds its exchange bar by
        // the timestamp the aggregate already carries. The same call installs
        // the feed's stamps into this state's aggregator as its period
        // partition (TimeframeAggregator::set_native_periods): the bucket's
        // span, label and completion bar are the native bar's own.
        int native_feed_index = -1;
        struct Labels {
            struct Directory;
            std::shared_ptr<Directory> directory;
            std::size_t begin = 0, size = 0;
            void clear() noexcept { directory.reset(); begin = size = 0; }
            void put(int64_t label, const Bar&);
            std::optional<Bar> find(int64_t label) const;
            std::size_t count(int64_t label) const { return find(label).has_value(); }
            std::size_t resident_bytes() const;
            std::size_t lower_bound(int64_t label) const;
        } native_bars_by_label;
        // Registration cadence, retained even when the legacy integer ratio
        // chose passthrough. Native preparation can then distinguish e.g.
        // a strictly coarser fractional ratio from an equal/finer request.
        std::string evaluator_input_tf;
        FixedPeriodClock fixed_clock;
    };

    std::vector<SecurityEvalState> security_eval_states_;
    // The raw feed used by security aggregators in the active run. This is the
    // chart input TF on the legacy path and the auxiliary TF on the split path.
    std::string security_input_tf_;

    // Native higher-timeframe request.security feeds: the exchange's own
    // bars of one timeframe each (TradingView's "D" bar on an intraday chart
    // is the settlement / official close, not the last intraday close). A
    // completed request.security bucket of a fed timeframe takes the native
    // bar's OHLCV; timing, other timeframes, chart and broker are untouched.
    // Layout-unconditional like the aux feed's siblings above.
    struct NativeSecurityFeed {
        std::string tf;
        int64_t seconds = 0;  // full day/week duration; -1 for a monthly feed
        std::vector<Bar> bars;
        // The stamps that these bars came with, where they have those of their dates for this run
        // (internal::dates_of_stamps). Else empty. A later run begins with them again.
        std::vector<int64_t> given;
        // All bars as they came, where this run reads the file without some of them: flat ones for dates that are no
        // days (open_native_feeds). Else empty. A later run begins with them again, too.
        std::vector<Bar> all;
        // In a file of weeks or months that bears dates and no times, or stamps outside the hours: the first bar whose
        // date isn't the first day of what it holds, the stamp with which it came, and whether the prices tell it
        // (internal::dated_elsewhere). The run says so and reads each date as that day all the same.
        struct DatedElsewhere {
            std::size_t bar;
            int64_t came;
            bool told;
        };
        std::optional<DatedElsewhere> dated_elsewhere;
        void take_given_stamps() {
            dated_elsewhere.reset();
            for (std::size_t i = 0; i < given.size(); ++i) bars[i].timestamp = given[i];
            given.clear();
            if (!all.empty()) bars = std::exchange(all, {});
        }
        // The same bars at the openings that they have among the run's rows, or beside rows of a
        // day with the stamps of these, where one of them has another stamp (open_native_feeds).
        std::vector<Bar> opened;
        // The same as rows() with the prices of the run's rows, if they are from another source
        // (internal::priced_as_rows). They only say where the last day on file ends (counted_from). Else empty.
        std::vector<Bar> priced;
        // The days that hold the session of a holiday as well, for which the file has no bar, and open with it
        // (internal::sessions_without_bar).
        std::vector<internal::SessionsWithoutBar::Joined> joined;
        // When the other dates open that a file of days lacks, although shorter rows trade on them. The bar before
        // lasts over them on file. But a week and a month count each of them by itself, and go by `days_of_weeks`: the
        // chart's days with these among them. Null where there is none (prepare_chart_day_partition). Beside a chart of
        // weeks or longer they are the holidays with which a chart bar ends, although a later day holds them on file.
        std::vector<int64_t> alone;
        std::shared_ptr<const NativeDayPartition> days_of_weeks;
        // Those that leave out the trading on a day off in front of them, of which the run was told: when the date of
        // each opens, with that trading, and when its own session does (internal::bars_behind_days_off). Where the week
        // or the month before holds the day off itself (`late_ends`), the list alone says when the next one opens, if
        // it still names that day.
        std::vector<std::pair<int64_t, int64_t>> behind_days_off;
        // Whether the file stamps each of them where it ends, as it does with the run's rows, or as the prices of
        // shorter rows or longer ones tell it (internal::told_by_shorter_rows, internal::told_by_longer_bars).
        bool ends_at_stamps = false;
        // Whether the prices of rows that are longer, or weeks or months as these are, tell that each of them has the
        // last close in front of it for its stamp, as Monday's day has Friday's (internal::told_by_rows). It counts for
        // the session that opens behind it then.
        bool behind_closes = false;
        // Whether prices have told which rows of a day these are (internal::stamped_as_rows), or some of the bars
        // open with a row of a later week or month (with_next_row). Then the stamps of the rows date the bars, and
        // not their own ones.
        bool dated_by_rows = false;
        // The openings of those rows, each with the bar's own stamp, which a request goes on to show
        // (internal::open_with_next_row).
        std::vector<std::pair<int64_t, int64_t>> with_next_row;
        // Which rows these bars hold where some of their stamps lie inside a date, and the first of these stamps
        // (internal::file_cut). Only rows shorter than a day tell it.
        internal::FileCut cut = internal::FileCut::none;
        int64_t cut_stamp = 0;
        // Which of them holds what trades on a date (internal::bar_of_date). Null for all but single days, and for days
        // that a clock has cut.
        std::shared_ptr<const internal::DaysOnFile> on_file;
        // Where each of them lasts from its stamp up to the next one (FileCut::at_stamps), these bars themselves as the
        // days, weeks or months of a request, up to their last prices (internal::periods_on_file, and among rows of a
        // day periods_beside_days). Else null.
        std::shared_ptr<const SessionDates> own_periods;
        // From when on each of such days counts for a week or a month, where one of them is stamped behind the last row
        // of a session that still trades (internal::count_by_first_rows). Else empty.
        std::vector<int64_t> first_rows;
        // The first row of the run beside these bars, which can lie ahead of them
        // (TimeframeAggregator::open_with_rows_ahead).
        int64_t rows_from = std::numeric_limits<int64_t>::max();
        // Whether the chart's own days go by the hours beside them, as beside no file: each of them goes on in the
        // next session, over a close, or its stamp is midnight, which stands for a date.
        bool days_by_hours = false;
        // Whether each of them holds its rows from the opening on that it has in `opened`, although its stamp lies
        // hours behind that, as the midnight of another place. The prices of the run's rows tell it.
        bool ahead_of_stamps = false;
        // Whether these weeks or months are put together by the dates on which the days open, and not by the trading
        // dates (internal::made_of_openings).
        bool made_of_openings = false;
        // The first of these bars that the run counts for another trading day than the one with whose first price it
        // opens, if most of those stamped at that time of the day are alike (opens_elsewhere).
        std::optional<internal::OtherOpening> elsewhere;
        // Where the hours leave no close between two days, each of them can hold most of the date that has its stamp.
        // It is that date's then, and the date alone ends elsewhere: the days on the list of all trading days, or
        // without one those on which the run's rows trade, as this file cuts them (internal::days_cut_by_file). Null
        // where it cuts none, and beside `own_periods`.
        std::shared_ptr<const SessionDates> cut_days;
        // The same among rows of a day, for weeks or months that end with a Sunday's short day
        // (internal::periods_among_days). Else null.
        std::shared_ptr<const SessionDates> among_days;
        // The same for weeks or months that are cut where these rows are (internal::cut_with_days), for a request of
        // their own timeframe alone. If one of them opens inside the last session of the bar before, they are
        // `own_periods`, too. Else null.
        std::shared_ptr<const SessionDates> with_days;
        // Else those of these weeks or months that close with trading on a date which the run was told is off, each up
        // to the end of that trading (internal::late_ends). Null where there is none. Beside a chart of days or longer
        // also the days that hold more than one session, as one that the exchange has joined with a holiday
        // (internal::ends_of_joined_days).
        std::shared_ptr<const SessionDates> late_ends;
        // Beside neither `own_periods` nor `cut_days`: single bars that go on over their end by the list of all trading
        // days (internal::periods_over_listed), or without it those on both sides of a night alone. On a chart within
        // the day else the days that share one by the list or by an entry (internal::periods_in_joined_days). Null for
        // none.
        std::shared_ptr<const SessionDates> over_listed;
        // The bar that holds `ms`, from its opening to its last price, if the hours and the list don't end it.
        const SessionDates::value_type* lasting(int64_t ms) const {
            const auto* const periods = own_periods ? own_periods.get() : over_listed.get();
            return periods ? dated_session(*periods, ms) : nullptr;
        }
        // Where a script's rows go on behind these bars: when the later days, weeks or months
        // open by the rows. No bar is on file for them.
        std::vector<int64_t> behind;
        // Found when a request first needs them. The same on both sides of these bars: when the days,
        // weeks or months open in front of the first one and behind the last one. And at which
        // minutes of the local day bars within the day open.
        std::optional<std::vector<int64_t>> beside;
        std::bitset<1440> times;
        // Whether the run's own weeks or months end with short days of this file, which count for the next ones here
        // (internal::rows_end_with_short_days). In a file of weeks or months: whether these end with short days of a
        // run that joins its chart from days.
        bool short_days_end_rows = false;
        const std::vector<Bar>& rows() const { return opened.empty() ? bars : opened; }
        // When the hours open the date of the last bar, if that one opens ahead of it (`joined`). No later bar shows
        // then how far it goes.
        std::optional<int64_t> last_date_opens() const {
            return joined.empty() || joined.back().bar + 1 != bars.size() ? std::nullopt
                                                                          : std::optional(joined.back().date_opens);
        }
    };
    std::vector<NativeSecurityFeed> native_security_feeds_;
    int64_t diag_native_security_substitutions_ = 0;
    int64_t diag_native_security_misses_ = 0;
    // Set by every change of native_security_feeds_ (an install, a
    // replacement or a removal, through set_native_security_feed or the
    // execution consumer's removal of its own feeds) and cleared when
    // prepare_native_security_feeds routes a run. A fixed-period read refuses
    // the run while it is set: the feed list changed after that routing.
    bool native_security_feeds_changed_ = false;

    bool hash_fixed_security_clocks(BrokerStateHashSink&) const noexcept;

private:
    RuntimeContextService runtime_contexts_;
};

/// What a strategy records for others to read: slots per bar, values per run, events.
class StrategyOutputs {
    friend class NativeStrategyHost;
    friend class NativeExecutionConsumer;

public:
    // --- Recorded outputs ---
    // Named slots of doubles kept per bar, values kept once per run, and
    // events with an optional text, written by a generated module or a C++
    // host and read through the strategy_outputs_* C exports. Off until a
    // caller enables recording; no matching, fill, margin, sizing, report or
    // hash path reads the record, and none of it is hashed. The host states
    // the shape once (declare_outputs), the boundary of every run
    // (output_run_begin) and the identity of every row (output_bar): a row is
    // a bar the host published, keyed by its open time. A violated
    // precondition throws std::logic_error coded engine_invariant; a cap the
    // run reached (outputs_limit) or a bar recalculated after its events were
    // cleared (outputs_rejected) throws std::runtime_error. Either fails the
    // run inside a callback with its text and code. See src/engine_report.cpp.
    struct OutputEvent {
        uint64_t sequence = 0;        // 1-based per run; a cleared one is never issued again
        int32_t output_index = 0;
        int32_t bar_index = 0;        // the row it was recorded on
        int64_t bar_open_ms = 0;
        int64_t bar_close_ms = 0;
        uint32_t ordinal_in_bar = 0;  // per output, from 0 within the row
        uint32_t phase = 0;           // the run's NativeRunPhase when recorded
        uint32_t confirmed = 1;       // 0 on a calculation of a partially finalized bar
        double value = 0.0;
        uint64_t message_hash64 = 0;  // FNV-1a 64 of the message bytes; 0 without one
        bool has_message = false;
        std::string message;
    };

    bool outputs_declared() const { return outputs_declared_; }
    // The readers behind the C exports. While recording is off the record is
    // empty and the counts are 0.
    int output_series_count() const { return outputs_enabled_ ? outputs_slots_ : 0; }
    int output_events_len() const { return static_cast<int>(output_events_.size()); }
    // Return the caller's own copy of the event and its message, or no event for an invalid index.
    std::optional<OutputEvent> output_event_at(int index) const;
    // Borrowed until mutation; the text view includes any embedded zeroes.
    bool output_event_view(int index, OutputEvent& fields, std::string_view& text) const;
    std::size_t output_event_resident_bytes() const noexcept;
    int output_constants_count() const { return outputs_enabled_ ? outputs_constants_ : 0; }
    // NaN for na, for a value not written this run, or out of range.
    double output_constant_value(int index) const;

    // Configure this thread's next hosts BEFORE their constructors declare
    // outputs. nullptr means unlimited; a negative value is a checked refusal.
    static int set_output_series_limit_checked(const std::int64_t* maximum,
                                               char* error, std::size_t capacity) noexcept;
    // 1: a declaration exceeded its operator limit since the last successful
    // setter; write that maximum. 0: none; -1: null destination. No allocation.
    static int output_series_limit_failure(std::int64_t* maximum) noexcept;

protected:
    // Read by generated code before each recorder call, as trace_enabled_ is.
    bool outputs_enabled_ = false;
    // The run's first write of an index stores it; a later one must be equal.
    // @host-seam (native_c_api.h, COVERAGE / BASE-CLASS SEAMS)
    void output_constant(int index, double value);

private:
    int outputs_slots_ = 0;
    int outputs_count_ = 0;
    int outputs_constants_ = 0;
    bool outputs_declared_ = false;
    bool output_run_begun_ = false;
    detail::OutputColumn<double> output_series_; // row-major, rows x slots; NaN unwritten
    std::vector<int64_t> output_open_ms_;
    std::vector<int64_t> output_close_ms_;
    struct RecordedEvents {
        struct State;
        std::shared_ptr<State> state;
        std::size_t count = 0;
        std::size_t size() const noexcept { return count; }
        bool empty() const noexcept { return !count; }
        void clear() noexcept { state.reset(); count = 0; }
        State& edit(const NativeStrategyHost& host);
        void append(const NativeStrategyHost&, const OutputEvent&, std::string_view);
        void rollback(const NativeStrategyHost&, uint64_t sequence);
    } output_events_;
    static_assert(sizeof(RecordedEvents) == sizeof(std::vector<OutputEvent>));
    uint64_t output_sequence_ = 0;               // the last sequence issued
    uint64_t output_row_seq_base_ = 0;           // its value when the last row opened
    uint64_t output_cleared_sequence_ = 0;       // the highest sequence a clear dropped
    detail::OutputColumn<uint32_t> output_ordinals_; // per output, within the last row
    detail::OutputColumn<double> output_constants_;
    detail::OutputColumn<uint8_t> output_constant_written_;

    static std::optional<std::int64_t> default_output_series_limit() noexcept;
    // Recorder admission only, outside execution state and its hashes, like
    // the output shape and recording switch. Existing hosts keep their setting.
    std::optional<std::int64_t> max_output_series_ = default_output_series_limit();
};

inline constexpr std::size_t kReportSinkHeldEquityPoints = 1;

} // inline namespace engine_script_run_v23
} // namespace pineforge

// Optional metrics C entry points, implemented in engine_report.cpp and
// declared here independently of pineforge.h's static-runtime inventory.
// Native modules advertise their certified execution adapter separately via
// strategy_metrics_only_capability_v1 (native_module.hpp).
// mode: 0=OFF, 1=ON (default);
// metrics_needed is the OR of kMetricsNeed*V1. The getter is an additive
// diagnostic transport; it does not extend pf_report_t.
extern "C" PF_API std::int32_t strategy_set_metrics_streaming_v1(
    void* strategy, std::uint32_t streaming_sharpe,
    std::uint64_t metrics_needed) noexcept;
extern "C" PF_API std::int32_t strategy_metrics_extent_receipt_v1(
    const void* strategy, pineforge::metrics::MetricsExtentReceiptV1* out) noexcept;

// The host that stands on these parts. It comes last, so that a file which
// includes this one alone has the whole of it.
#include <pineforge/native_host.hpp>
