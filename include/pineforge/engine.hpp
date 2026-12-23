#pragma once
#include <atomic>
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

    double entry_fee(double part,
                     order_action::Arithmetic how = order_action::Arithmetic::TenDigits) const {
        if (part == 0.0) return 0.0;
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
        edit().push_back(std::move(lot));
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
    // Of the lots from `first` on and before `end`, those without units leave.
    void drop_empty(size_type first, size_type end) {
        auto& lots = edit();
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
    // The first `count` lots look at a price that is not put on its tick, that of a fill.
    void look_at_fill(double price, bool is_long, size_type count) noexcept {
        order_action::count_work(&order_action::TradeWork::lot_values, count);
        for (size_type i = 0; i < count; ++i) lots_[i].look(price, price, is_long);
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
    // Per-bar trace records emitted by ``BacktestEngine::trace`` calls. Both
    // arrays are heap-allocated by ``fill_report`` and freed by
    // ``free_report``; both are nullptr / 0-length when tracing was disabled
    // or no calls were made. ``trace_names`` is a flat name table — each
    // ``TraceEntryC.name_id`` indexes into it. Pointers in ``trace_names``
    // are stable C-strings owned by the live ``BacktestEngine`` instance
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

// Reopened here so the row source and the engine it borrows live in the same
// ABI epoch (the inline namespace is the same one that holds BacktestEngine).
inline namespace engine_script_run_v23 {
class BacktestEngine;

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
    explicit OpenReportRowSource(const BacktestEngine* owner) : owner_(owner) {}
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
    const BacktestEngine* owner_ = nullptr;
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
    friend class BacktestEngine;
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
// a host writes into it: BacktestEngine::hash_host_extension receives the sink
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
// Broker dispatch itself is virtual on BacktestEngine and never discovers a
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
    friend class BacktestEngine;
    friend class NativeExecutionConsumer;
    using Points = std::vector<pf_equity_point_t>;
    Points points_;

    EquityCurve& operator=(const EquityCurve&) = default;

public:
    EquityCurve() = default;
    EquityCurve(const EquityCurve&) = default;

    std::size_t size() const noexcept { return points_.size(); }
    std::size_t capacity() const noexcept { return points_.capacity(); }
    bool empty() const noexcept { return points_.empty(); }
    const pf_equity_point_t* data() const noexcept { return points_.data(); }
    const pf_equity_point_t& operator[](std::size_t at) const { return points_[at]; }
    const pf_equity_point_t& front() const { return points_.front(); }
    const pf_equity_point_t& back() const { return points_.back(); }
    Points::const_iterator begin() const noexcept { return points_.begin(); }
    Points::const_iterator end() const noexcept { return points_.end(); }
    operator const Points&() const noexcept { return points_; }
    void reserve(std::size_t points) { points_.reserve(points); } // room for a curve of its own
};

// A number of a run under the name of a field: `Ask`, a function of the engine, works it out
// whenever somebody reads it. It turns into that number by itself, so
// `double drop = max_drawdown_;` is all a program writes. It can't be set and it can't be
// copied. Where a template has to guess the type, write `double(max_drawdown_)`.
template <auto Ask>
class RunValue;
template <class Engine, class Number, Number (Engine::*Ask)() const>
class alignas(Number) RunValue<Ask> {
    friend Engine;
    // How far it lies behind the start of its engine. A copied engine asks itself.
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

class BacktestEngine {
protected:
    // The consumer is the kernel's own execution authority, so this
    // friendship is also the access path for the request.security feed
    // machinery a native higher-timeframe subscription drives:
    // register_security_eval, prepare_native_security_feeds and
    // feed_security_eval_state stay protected members of this class and are
    // still out of reach of host code, while the consumer calls them at
    // begin and from its accepted-input path. No member moved and no
    // behaviour changed for this.
    friend class NativeExecutionConsumer;
    friend class NativeStrategyHost;
    // The terminal range-end row source rebuilds rows through the engine's
    // non-mutating close builder and reads the live lots.
    friend class OpenReportRowSource;
    struct NativeConsumerBindTag { explicit NativeConsumerBindTag() = default; };
    explicit BacktestEngine(NativeConsumerBindTag);
    IExecutionConsumer& execution_consumer();
    const IExecutionConsumer& execution_consumer() const;
    // The host's own durable state, folded last into broker_state_hash():
    // called exactly once per hash, after the kernel's generic broker state.
    // A host whose next decision depends on state the kernel does not own — a
    // regime, a counter, a model — overrides this and folds it, under its own
    // domain tag, so a replay that diverges there diverges in the hash. The
    // override replaces the default; call BacktestEngine::hash_host_extension
    // first to keep the default's bytes and append to them. A host that
    // overrides nothing folds exactly what it always folded: the default
    // forwards to the deprecated spelling below, whose default is the
    // "source:none" marker.
    // @host-seam (native_c_api.h, COVERAGE / BASE-CLASS SEAMS)
    virtual void hash_host_extension(BrokerStateHashSink&) const;
    // Deprecated spelling of hash_host_extension, named by the source layer
    // before a bare host could extend the fold. Still folded when it is the
    // only one overridden, so an existing subclass compiles and hashes
    // unchanged; the kernel itself calls hash_host_extension only.
    // @host-seam (native_c_api.h, COVERAGE / BASE-CLASS SEAMS)
    virtual void hash_source_extension(BrokerStateHashSink&) const;
    virtual std::uint64_t broker_state_hash_projection() const;
    std::uint64_t broker_state_hash_from_execution_hash(std::uint64_t) const;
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
    bool account_fx_identity_ = false;  // Run uses quote units; keep the supplied FX for reuse.
    // The scalar rate that the last run began with, 1.0 where it used quote
    // units. Only the state's hash reads it.
    double account_currency_fx_broker_rate_ = 1.0;

    int64_t trade_start_time_ = std::numeric_limits<int64_t>::min();


    // --- SymInfo + Input injection ---
    SymInfo syminfo_;
    int64_t last_bar_time_ = 0;
    int last_bar_index_ = 0;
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

    // --- Runtime state ---
    Bar current_bar_;
    int bar_index_ = 0;
    uint64_t next_order_incarnation_ = 1;
    TradeLedger trades_;
    // Report-only rows for a position still open when the feed ends, produced
    // by NativeExecutionConsumer::record_open_position_report_rows when the
    // spec asks for them (NativeRunSpec::report_open_position_at_end). They
    // are merged behind trades_ by fill_trades_section and never enter
    // trades_, the realized sums, or the live position (a stream continues it).
    // R12: the source stores only the terminal mark; see OpenReportRowSource.
    OpenReportRowSource range_end_trades_{this};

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
    using WonTrades = RunValue<&BacktestEngine::won_trades>;
    using LostTrades = RunValue<&BacktestEngine::lost_trades>;
    using EvenTrades = RunValue<&BacktestEngine::even_trades>;
    WonTrades win_trades_count_{this};
    LostTrades loss_trades_count_{this};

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
    using EquityPeak = RunValue<&BacktestEngine::equity_peak>;
    using EquityLow = RunValue<&BacktestEngine::equity_low>;
    using LargestDrawdown = RunValue<&BacktestEngine::largest_drawdown>;
    using LargestRunup = RunValue<&BacktestEngine::largest_runup>;
    using LargestDrawdownPercent = RunValue<&BacktestEngine::largest_drawdown_pct>;
    using LargestRunupPercent = RunValue<&BacktestEngine::largest_runup_pct>;
    EquityPeak max_equity_{this};         // peak in force
    LargestDrawdown max_drawdown_{this};  // maximum drawdown (positive number)
    LargestRunup max_runup_{this};        // maximum runup (positive number)
    EquityLow min_equity_{this};          // low in force

    // --- Per-script-bar equity curve (metrics + pf_report_t exposure) ---
    // SUMMARY_ONLY uses exactly one editable point; the fixed prefix lives
    // outside the broker-state region below.
    EquityCurve equity_curve_;
    int64_t bars_in_market_ = 0;     // script bars with an open position at close
    double first_bar_open_ = std::numeric_limits<double>::quiet_NaN();  // fallback until a fill

    // --- Per-script-bar broker-state hash recording (ABI v4 live-runtime
    // surface, task 6). Default off: empty vector, empty report array,
    // every historical run byte-identical to before this flag existed. See
    // set_broker_state_hash_recording() and broker_state_hash(). ---
    bool broker_state_hash_recording_ = false;
    std::vector<uint64_t> broker_state_hashes_;
    void prepare_recorded_hash();

    // --- Position-size extremes (strategy.max_contracts_held_*) ---
    double max_contracts_held_all_ = 0.0;
    double max_contracts_held_long_ = 0.0;
    double max_contracts_held_short_ = 0.0;

    // --- Even-trade counter (strategy.eventrades) ---
    EvenTrades eventrades_count_{this};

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
        BacktestEngine& engine_;
    public:
        explicit MetricsStreamingAttemptV1(BacktestEngine& engine) : engine_(engine) {}
        ~MetricsStreamingAttemptV1() {
            // A refused preflight also consumes the external attempt binding.
            // Construction inspects no plan/feed and changes no failure order.
            auto& s = engine_.metrics_streaming_;
            s.pending_plain = s.prepared = false;
            s.pending_plan = {};
            s.pending_failed_plain_inputs = 0;
        }
        MetricsStreamingAttemptV1(const MetricsStreamingAttemptV1&) = delete;
        MetricsStreamingAttemptV1& operator=(const MetricsStreamingAttemptV1&) = delete;
    };
    void begin_metrics_streaming_v1(bool admitted_shape);
    void sync_metrics_streaming_held_v1() const;
    void finish_metrics_streaming_v1(
        metrics::MetricsRatioCurveV1, pf_equity_stats_t* = nullptr) const;
    template<class Source>
    void observe_metrics_curve_v1(const Source& curve, std::int64_t count,
                                  pf_equity_stats_t* equity = nullptr) const {
        finish_metrics_streaming_v1(
            {const_cast<Source*>(&curve), count,
             [](void* context, std::int64_t index) {
                 return (*static_cast<const Source*>(context))[index];
             }}, equity);
    }

public:
    // Separate equity-mode helper; set_report_mode_v1 does not call it. The envelope owner must
    // first establish replay/presentation eligibility and all OTHER sequence
    // policies. This helper alone does not advertise a complete mode provider.
    // Status values follow the versioned contract: accepted=0, invalid=-1,
    // busy=-3, conflict=-4, replay unavailable=-5 (SUMMARY_ONLY with a
    // registered execution observer). A refusal preserves the pending mode.
    // Configuration takes effect at the next run begin.
    int set_equity_report_mode(ReportMode mode);
    ReportMode equity_report_mode() const {
        return active_equity_report_mode_;
    }
    std::int64_t equity_logical_point_count() const;
    pf_equity_point_t recorded_equity_point(std::size_t index) const;
    void replace_equity_point(std::size_t index, const pf_equity_point_t& point);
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

protected:
    // Host-installed excursion capability (RULING A48).  Transient run
    // wiring, not durable broker state: reset_run_state clears it and the
    // consumer reinstalls it once per run when the host declares ownership.
    LotExcursionHook lot_excursion_hook_;
    // The entry-side declaration of that capability: the owner of a lot's
    // excursion names where the lot's opening fill sits on its entry bar, and
    // the kernel derives the two entry-bar mask flags of every lot booked
    // under `entry_incarnation` from the bar's path, walked in the leg order
    // the run declares (NativeRunSpec::path_order, the order the matcher
    // walks).  A fill the path never reaches leaves that lot's flags as they
    // were.  The flags are durable lot state: they are folded into the run
    // hash and handed back to the owner on the closing row's
    // ClosedLotExcursionFacts.
    // @host-seam (native_c_api.h, COVERAGE / BASE-CLASS SEAMS)
    void declare_opened_lot_entry_bar_mask(uint64_t entry_incarnation,
                                           const Bar& entry_bar,
                                           OpenedLotFillPoint fill_point);
    // Continuation digest at the last script point, or a mark for it while a
    // KernelRecorded run lasts. Teardown moves the consumer into Completed and
    // would otherwise change the scalar relative to the recorded array; source
    // state is still folded live so post-run mutations remain visible.
    uint64_t last_script_continuation_hash_ = 0;
    bool last_script_continuation_valid_ = false;
    // Questions about the present book. None places an order or changes the
    // account: a program trades through submit() and execute_current(). The
    // machine that holds the lots picks them, as for an order. The answer is
    // the order's: a question counts its size in the unit that the book would
    // take for this order, and leaves the book as it is. A size that no unit
    // counts is UnrepresentableQuantity, but a close takes what is held,
    // however much it names. Before the first run nothing is held.
    execution::SettlementInspection inspect_native_settlement(
        const execution::Action& action, const execution::Fill& fill) const;
    // Synchronous selected-close extensions. Book preserves the original
    // action semantics; OpeningExposure permits only Flatten/Reduce and is
    // revalidated against the current physical book on every call. The notional
    // and the charges convert at the active bar's opening rate.
    execution::SettlementInspection inspect_native_settlement_scoped(
        const execution::Action& action, const execution::Fill& fill,
        execution::CloseScope scope) const;
    // The same inspection at an explicit account-currency rate: the resulting
    // notional and the quoted charges convert at `fx` and no clock is read.
    // inspect_native_settlement_scoped() is this at the account's current rate.
    execution::SettlementInspection inspect_native_settlement_scoped_at(
        const execution::Action& action, const execution::Fill& fill,
        execution::CloseScope scope, double fx) const;
    // --- Additive selected close (not a CloseScope overload) ---
    execution::SettlementInspection inspect_native_settlement_selected(
        const execution::Action& action,
        const execution::Fill& fill,
        const execution::SelectedOpeningSet& selection) const;
    // The selected inspection at an explicit account-currency rate, as
    // inspect_native_settlement_scoped_at is the scoped one.
    execution::SettlementInspection inspect_native_settlement_selected_at(
        const execution::Action& action,
        const execution::Fill& fill,
        const execution::SelectedOpeningSet& selection, double fx) const;
    // --- Additive non-applying account/effect projection ---
    execution::AccountEffectProjection project_native_settlement_v1(
        const execution::Action& action,
        const execution::Fill& fill) const;
    // The same projection at an explicit account-currency rate: its rows, its
    // quoted charges, its notional and its marked equity convert at `fx`, and
    // no clock is read. project_native_settlement_v1() is this at the
    // account's current rate.
    execution::AccountEffectProjection project_native_settlement_at(
        const execution::Action& action,
        const execution::Fill& fill, double fx) const;
    execution::AccountEffectProjection project_native_settlement_scoped_v1(
        const execution::Action& action,
        const execution::Fill& fill,
        execution::CloseScope scope) const;
    execution::AccountEffectProjection project_native_settlement_selected_v1(
        const execution::Action& action,
        const execution::Fill& fill,
        const execution::SelectedOpeningSet& selection) const;
    // Opposite-book reversal to an exact signed exposure. Unlike Transact,
    // the opening is not a remainder of transaction units minus held units.
    // These calls only quote the reversal. Submit a native_order::ReverseTo
    // request for execution by the order machine.
    execution::SettlementInspection inspect_native_reversal_v1(
        const execution::ReverseTo& reversal,
        const execution::Fill& fill) const;
    // The reversal inspection at an explicit account-currency rate.
    execution::SettlementInspection inspect_native_reversal_at(
        const execution::ReverseTo& reversal,
        const execution::Fill& fill, double fx) const;
    execution::AccountEffectProjection project_native_reversal_v1(
        const execution::ReverseTo& reversal,
        const execution::Fill& fill) const;
    // Native account value: realized balance plus the marked position minus
    // their remaining paid entry costs, for every fee type. No Pine sizing or
    // end-of-range reporting convention participates in this value.
    double marked_equity(double price) const;
    // The same value at an explicit account-currency rate, and its only
    // implementation: marked_equity(price) is this at the account's current
    // rate, a margin check calls it at the rate of the price it looks at. The
    // account that a run's own queue trades in answers itself.
    double marked_equity_at(double price, double fx) const;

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
    // A result takes a price on the tick as the account writes that tick, if the
    // account's marks stand on ticks. Any other price goes in as it is.
    double accounting_price(double price) const;
    // The price at which the account sees a print: the print itself where the
    // account has no tick, otherwise the print on the declared tick,
    // independently of price bands.
    double position_mark(double price) const { return mark_step().mark(price); }
    detail::MarkStep mark_step() const;
    double calculation_mark(double chart_price) const;
    double chart_close_mark() const { return calculation_mark(current_bar_.close); }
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
    double level_on_price_grid(double level) const {
        const auto grid = symbol_grid(syminfo_.mintick, qty_step_);
        const auto prices = grid.prices.grid(grid.tick);
        const double band = internal::PriceGrid::band_points / grid.prices.scale;
        return prices.nearby(level, band * ((1.0 / grid.prices.scale) / prices.step()));
    }
    // --- Commission helper ---
    // PERCENT commission is a % of the order's notional value. The notional
    // (fill_price × qty × pointvalue) is in the symbol's QUOTE currency; the
    // commission a strategy() reports is in ACCOUNT currency, so it needs the
    // same instrument->account conversion as the margin gate below
    // (account_currency_fx_, default 1.0 — no-op for the corpus). Cash-per-
    // order / cash-per-contract are already account-currency-native (a
    // trader configures "$20 per contract" in their own currency), so they
    // are untouched.
    double calc_commission(double fill_price, double qty) const {
        // Only a percentage converts, so only it reads the current rate.
        return calc_commission_at(fill_price, qty,
                                  commission_type_ == CommissionType::PERCENT
                                      ? active_account_currency_fx() : 1.0);
    }
    // calc_commission at an explicit account-currency rate `fx`: what a row
    // that converts at a rate of its own charges. A percentage follows the signed
    // price, as the account books it: a fill below zero is credited.
    double calc_commission_at(double fill_price, double qty, double fx) const {
        return order_action::fill_commission(commission_type_, commission_value_, fill_price,
                                             syminfo_.pointvalue, fx, qty, arithmetic());
    }

    // Quote the entire order before dividing it among the trades.
    double execution_ticket(const execution::Fill& fill, double units, double fx) const;

    double open_entry_commission(const PyramidEntry& pe) const {
        return allocated_entry_commission(pe, pe.qty);
    }

    // Add paid entry charges in book order.
    double open_entry_fees(const detail::LotBook& lots) const {
        double paid = 0.0;
        for (const auto& lot : lots.raw()) paid += open_entry_commission(lot);
        return paid;
    }
    // Those of the open position, as its account counts them: the sum that each fill brings.
    double paid_entry_fees() const {
        return open_entry_fee_total_;
    }

    double allocated_entry_commission(const PyramidEntry& pe, double units) const {
        return pe.entry_fee(units, arithmetic());
    }

    void snapshot_entry_commission(PyramidEntry& pe) const {
        pe.set_entry_commission(order_action::commission_basis(calc_commission(pe.price, pe.qty), pe.qty,
                                                               arithmetic()));
    }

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

    // Native cash and equity orders convert to units once at the call.
    // The kernel checks those units at placement for both timing tags.
    // The order machine checks maintenance.
    // What a script-visible position accessor reads around a close is decided
    // by NativeCloseExecution, not by a freeze in this class.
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
    auto trade_list_fold() const { return trades_.percent_fold(); }
    double net_profit() const { return net_profit_sum_; }
    double gross_profit() const { return read_profit_sums().gains; }
    // Closed trades alone, and signed: below zero for losses. The report
    // states the amount.
    double gross_loss() const { return closed_profit_sums().losses; }
    double current_equity() const { return initial_capital_ + net_profit(); }
    // What a price adds the open position to: the closed trades alone, or less the fees
    // of the open lots where the losses hold them. The account counts the same.
    double closed_equity() const {
        return losses_hold_open_fees()
            ? initial_capital_ + closed_profit_sums().net(open_entry_fee_total_) : current_equity();
    }

    // The run's largest rise and drop as parts of the first capital.
    double max_runup_percent() const {
        return (initial_capital_ > 0.0) ? (max_runup_ / initial_capital_) * 100.0 : 0.0;
    }
    double grossprofit_percent() const {
        return (initial_capital_ > 0.0) ? (gross_profit() / initial_capital_) * 100.0 : 0.0;
    }
    double grossloss_percent() const {
        return (initial_capital_ > 0.0) ? (gross_loss() / initial_capital_) * 100.0 : 0.0;
    }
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
    double open_trades_capital_held() const {
        if (position_side_ == PositionSide::FLAT) return 0.0;
        return std::abs(position_qty_ * position_entry_price_) * syminfo_.pointvalue;
    }

    // The average already weights the booked prices. It need not be on
    // the tick grid. The new mark is the price as the account sees it.
    double position_profit_at(PositionSide side, double average, double qty,
                              double price, double fx) const {
        if (side == PositionSide::FLAT) return 0.0;
        return order_machine::position_profit(average, position_mark(price),
            side == PositionSide::SHORT ? -qty : qty, syminfo_.pointvalue, fx);
    }

    // Gross open profit. Paid entry fees belong to the account, once.
    double open_profit(double current_price) const {
        if (position_side_ == PositionSide::FLAT) return 0.0;
        return open_profit_at(current_price, active_account_currency_fx());
    }
    // open_profit at an explicit account-currency rate `fx`.
    double open_profit_at(double current_price, double fx) const {
        return position_profit_at(position_side_, position_entry_price_, position_qty_,
                                  current_price, fx);
    }

    // What closed_equity() lacks: the open profit, less the entry fees on the
    // remaining units unless the losses hold them.
    double net_open_profit(double gross) const {
        return losses_hold_open_fees() ? gross : gross - open_entry_fee_total_;
    }

    // The report settings the run was started with (NativeRunSpec).
    bool report_every_look() const;
    bool report_entry_fee_when_paid() const;
    int uncounted_open_rows() const {
        return range_end_trades_.counted() ? 0 : static_cast<int>(range_end_trades_.size());
    }
    // The open part of the report's equity: gross while an entry's fee waits
    // for its close, net where it counts from the moment it is paid.
    double reported_open_profit(double gross) const {
        return report_entry_fee_when_paid() ? net_open_profit(gross) : gross;
    }
    // The report's equity at this open profit. fee_when_paid is the run's
    // NativeRunSpec::report_entry_fee_when_paid. A fee that waits for its close
    // is in neither part, also where the losses hold it.
    double reported_equity(double gross, bool fee_when_paid) const {
        return fee_when_paid ? closed_equity() + net_open_profit(gross) : current_equity() + gross;
    }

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
    // fee_when_paid is the run's NativeRunSpec::report_entry_fee_when_paid, rate
    // the account's currency for one unit of the symbol's.
    ClosingMark closing_mark(bool fee_when_paid, double rate) const;
    ClosingValue closing_value() const;
    pf_equity_point_t sample_equity_point(int64_t script_bar_ts, ClosingValue close);
    double terminal_open_profit() const;

    void mark_range_end_equity(const pf_equity_point_t& last, report::EquityBasis basis) const {
        // The terminal trade rows are quotes, not settlements.
        if (report_replay_state())
            amend_report_replay_point(last.time_ms, basis, net_open_profit(last.open_profit));
    }

    int count_wintrades() const { return win_trades_count_; }
    int count_losstrades() const { return loss_trades_count_; }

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

    // --- Bar magnifier state ---
    bool bar_magnifier_enabled_ = false;
    bool barstate_islast_ = false;
    // When true, the intrabar path scales per-sub-bar sample count by
    // (sub_bar.volume / mean_sub_bar_volume) within each script bar — dense
    // tick approximation on high-volume sub-bars without real tick data.
    // The flag reaches the host as NativeBeginArgs::magnifier_volume_weighted;
    // a host that projects the magnifier into the run's IntrabarPath carries
    // it as that path's volume_weighted, which the execution consumer's
    // deliver_intrabar_script samples by (sample_price_path_volume_weighted).
    bool magnifier_volume_weighted_ = false;

    // @broker-state begin
    // Monotonic cross-bar fill sequence counter, folded with the broker
    // state. The Pine adapter advances it (PineStrategyHost, one step per
    // applied broker instruction) and compares its placement fact
    // `signal_close_mc_fill_seq` against it in fill-time gates that cross the
    // bar boundary; the kernel only resets and folds it.
    uint64_t broker_fill_event_seq_ = 0;
    // @broker-state end

    // Session-day facts are the native decision context's
    // (NativeDecisionContext::in_session and its neighbours, market_driver.hpp);
    // a host that keeps flags of its own stores them itself.
    // --- Timeframe state ---
    std::string input_tf_;
    std::string script_tf_;
    // Cached internal::tf_to_clock_seconds(script_tf_). Refresh immediately after
    // every assignment to script_tf_ (the one writer is the Pine host's
    // scheduler_name_timeframes). Avoids a string parse per read.
    int script_tf_seconds_ = 0;
    int64_t prev_bar_timestamp_ = 0;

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
    };
    std::vector<NativeSecurityFeed> native_security_feeds_;
    int64_t diag_native_security_substitutions_ = 0;
    int64_t diag_native_security_misses_ = 0;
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

    // Live-runtime surface (ABI v4). All default off/zero; historical runs are
    // byte-identical when untouched (tests/test_live_flags_off_identity.cpp).
    int last_run_status_ = 0;               // 0 completed, 1 NOT_COMPLETED (abort)

    // Cooperative abort: set from any thread via request_abort();
    // consumed by the run in progress at the top of each bar-loop iteration
    // via check_abort(), which unwinds the run with AbortRequested. Cleared
    // at every run() entry, so a request made while idle is a no-op.
    //
    // AbortFlag wraps std::atomic<bool> in a copy/move-constructible shell:
    // std::atomic itself has its copy/move members deleted, and a caller
    // (a test helper, say) may return a BacktestEngine subclass by value,
    // which needs the class to stay
    // implicitly copyable. Copying/moving never carries an in-flight abort
    // request across — there is no "run in progress" on a copy — so the
    // copy always starts cleared.
    struct AbortFlag {
        std::atomic<bool> value{false};
        AbortFlag() = default;
        AbortFlag(const AbortFlag&) noexcept {}
        AbortFlag(AbortFlag&&) noexcept {}
        AbortFlag& operator=(const AbortFlag&) noexcept {
            value.store(false, std::memory_order_relaxed);
            return *this;
        }
        AbortFlag& operator=(AbortFlag&&) noexcept {
            value.store(false, std::memory_order_relaxed);
            return *this;
        }
        bool load(std::memory_order order) const { return value.load(order); }
        void store(bool v, std::memory_order order) { value.store(v, order); }
    };
    AbortFlag abort_requested_;
    struct AbortRequested {};               // thrown inside the bar loops only
    void check_abort() {
        if (abort_requested_.load(std::memory_order_relaxed)) throw AbortRequested{};
    }

    detail::OutputColumn<TraceEntryC> trace_buffer_;
    detail::TraceNames trace_names_;
    std::unordered_map<std::string, int32_t> trace_name_index_;

    int32_t intern_trace_name(const std::string& name);

    int64_t diag_input_bars_processed_ = 0;
    int64_t diag_script_bars_processed_ = 0;
    int64_t diag_magnifier_sub_bars_processed_ = 0;
    int64_t diag_magnifier_sample_ticks_processed_ = 0;
    int diag_script_tf_ratio_ = 0;
    bool diag_needs_aggregation_ = false;

    // Captured by the public run() wrappers when the underlying engine logic
    // throws. Cleared at the start of every run(). Surfaces through
    // last_error() / strategy_get_last_error() so the C ABI never
    // unwinds a C++ exception across the extern "C" boundary.
    std::string last_error_;

    // Registers one aggregating evaluator: the requested timeframe's buckets
    // built from the run's evaluator input timeframe, passthrough when the
    // two are equal. Publication modes are not the kernel's: a source host
    // keeps its own per-sec_id semantics beside this state and a native
    // subscription's modes are the consumer's delivery rules.
    void register_security_eval(int sec_id, const std::string& requested_tf,
                                const std::string& input_tf);
    // The one path to evaluate_security(): installs the requested context's
    // bar index for the evaluator's TA members (ta::bar_context()) for the
    // duration of the dispatch. `bar_index` is the 0-based index of the
    // requested-context bar being evaluated — the just-completed bucket for a
    // complete evaluation (eval_complete_count - 1), the in-progress bucket
    // for a partial one (eval_complete_count) — so every
    // compute()/recompute() dispatch of one requested bar rewrites the same
    // ring slot, and a conditional window call inside the security expression
    // is addressed exactly like TradingView addresses it.
    void dispatch_security_eval(SecurityEvalState& state, const Bar& bar,
                                bool publish, int64_t bar_index);
    // The generic evaluator step for one input bar: aggregate, take the
    // native bar of a completed bucket where a feed serves the timeframe,
    // and dispatch the completed bucket. Publication at the last contributing
    // input is the consumer's; a source host composes its own step.
    void feed_security_eval_state(SecurityEvalState&, const Bar& input_bar, bool confirmed = false,
                                  std::optional<int64_t> next = std::nullopt);
    // An auxiliary series resolves intervals in the timeframe of its own
    // contributing bars, independently of the primary input's timeframe.
    void feed_security_eval_state(SecurityEvalState& state, const Bar& input_bar,
                                  const std::string& feed_tf, bool confirmed = false,
                                  std::optional<int64_t> next = std::nullopt);
    // A subscription takes both completed prices in order and evaluates
    // each at delivery. A direct feed evaluates them immediately. `keeper`
    // holds what the calendar has answered from one input to the next.
    AggregatedBar aggregate_security_input(SecurityEvalState&, const Bar&,
                                            const std::string& feed_tf, bool confirmed,
                                            std::optional<int64_t> next,
                                            const internal::EarlyOpenings* keeper = nullptr);
    // `open_is_held`: the caller has seen that the hours hold the opening of
    // the chart bar this input belongs to. `kept`: the request's own answers
    // of the calendar, which the caller has put under the mark of this moment.
    AggregatedBar aggregate_request_input(TimeframeAggregator& aggregator,
        const Bar& bar, const std::string& input, const std::string& target,
        std::optional<int64_t> next, std::optional<int64_t> caller_close,
        bool confirmed, const SessionDates& dates,
        const std::string& timezone, const std::string& session, bool open_is_held = false,
        internal::KeptPeriods* kept = nullptr);
    bool native_fixed_security_clock(const SecurityEvalState&) const;
    std::optional<AggregatedBar> next_native_fixed_security_bar(
        SecurityEvalState&, int64_t horizon_ms, int64_t input_ms = 0,
        std::optional<int64_t> next_input_ms = std::nullopt);
    bool hash_fixed_security_clocks(BrokerStateHashSink&) const noexcept;

    // A new batch run (including stream_begin's historical warmup) starts a
    // fresh script lifecycle. Called once after broker reset, before any
    // requested/chart computation or per-bar checkpoint. Generated subclasses
    // reset their own persistent state here, then optionally prepare the
    // current run's static TA cache. Config/inputs/feeds belong to the engine
    // and survive. Streaming ticks and fill recalculations never call this.
    virtual void prepare_script_run(const Bar*, int, bool) {}

    virtual void configure_security_evaluators() {}
    virtual void evaluate_security(int sec_id, const Bar& bar, bool is_complete) {}
    virtual void clear_security(int sec_id) {}
    // The TA-library ambient settings a host asks for while one requested
    // series is evaluated. The kernel's own step (feed_security_eval_state)
    // asks once for each completed bar it dispatches, just before
    // evaluate_security(), and holds the answer for that evaluation only.
    // Every field asks for nothing by default and the default answer is
    // empty, so a host that does not override this runs exactly as before.
    struct SecurityEvalAmbient {
        // Raise ta::ema_na_warmup_flag() for the evaluation, so a ta::EMA
        // that names no seeding and first computes inside it latches
        // EmaSeeding::SimpleAverage. Raise-only: false leaves the value in
        // force as it is, an enclosing scope's included.
        bool ema_na_warmup = false;
    };
    virtual SecurityEvalAmbient security_eval_ambient(const SecurityEvalState&) const {
        return {};
    }
    void evaluate_security_completion(SecurityEvalState&, const Bar&, int input_count,
                                      SecurityEvalAmbient);

    // Generated-state transaction hooks for calc_on_order_fills. Snapshot is
    // called once before the broker walks a historical bar; restore precedes
    // every fill recalc and the ordinary close execution. The completed
    // ordinary-close execution becomes the committed checkpoint. Historical
    // post-C fill recalculations start from it, recompute its current-bar
    // history slot, and are rolled back after their broker effects persist.
    // On a live bar each calculation before the close stands between a
    // snapshot and a restore. A script without these hooks keeps what such a
    // calculation has written.
    virtual void snapshot_script_state() {}
    virtual void restore_script_state() {}
    virtual void commit_script_state() {}
    // What the strategy itself keeps from one calculation to the next, for a run
    // that is saved and loaded whole (pineforge/save/strategy.hpp). Called only
    // between two calculations. False says that the class does not tell; such a
    // run comes back by playing its inputs again.
    virtual bool save_script_state(save::Writer&) const { return false; }
    virtual bool load_script_state(save::Reader&) { return false; }
    // The same for the kind of host that runs the strategy: for a script its orders
    // and all that its language keeps. A load is handed the history of the run again.
    virtual bool save_host_state(save::Writer&) const { return false; }
    virtual bool load_host_state(save::Reader&, const Bar* /*history*/, int /*n*/) { return false; }

    // Magnifier helpers


    virtual void finalize_bar() {}

    // Settled results already include both charges on the units sold.
    // Deduct only the opening charges still carried by the remaining lots.
    static double closed_money(double settled_balance, double outstanding) {
        return settled_balance - outstanding;
    }
    // The curve's last points can still wait to be taken into the extremes. Whoever reads
    // or moves these takes them first, each as fold_closing_equity would have done.
    void take_points() const noexcept { if (taken_.waiting) take_waiting_points(); }
    metrics::EquityExtremes equity_extremes() const { take_points(); return taken_.best; }
    // The same without the points that still wait.
    const metrics::EquityExtremes& taken_extremes() const noexcept { return taken_.best; }
    // Puts all of them back to where they once stood.
    void keep_extremes(const metrics::EquityExtremes& best, double low, double peak) {
        taken_ = {best, low, peak, 0};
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
    void observe_lot(double settled_balance, double outstanding, double open) {
        // The source account can be a whole round ahead of the host ledger.
        // Keep its own operands, including the charge on the surviving units.
        auto marks = curve_marks();
        marks.lot_equity = settled_balance + (open - outstanding);
        marks.lot_open = open;
        marks.pending = true;
        set_curve_marks(marks);
        const double closed = closed_money(settled_balance, outstanding);
        take_points();
        taken_.best.settle(closed, open, taken_.low, taken_.peak);
        if (std::isfinite(window_low_))
            report_sink_state_.equity_prefix.settle(closed, open, window_low_, window_peak_);
    }
    // Measures the equity once, at this price and rate. The report walks the
    // points of the curve by the same step.
    void fold_equity_at(double price, double fx) {
        fold_closing_equity(reported_equity(open_profit_at(price, fx), report_entry_fee_when_paid()));
    }
    // Once per closing calculation, with the equity at the bar's close. The
    // curve's point of that calculation takes the same value.
    void fold_closing_equity(double equity) {
        take_points();
        take_equity(equity);
    }
    void take_equity(double equity) const noexcept {
        order_action::count_work(&order_action::TradeWork::running_values);
        // Inside what the run has seen a value moves none of them.
        if (equity > taken_.peak || equity < taken_.low || taken_.peak - equity > taken_.best.drawdown
                || equity - taken_.low > taken_.best.runup)
            taken_.best.close(equity, taken_.low, taken_.peak);
        if (std::isfinite(window_low_))
            report_sink_state_.equity_prefix.close(equity, window_low_, window_peak_);
    }
    void take_waiting_points() const noexcept;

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

    int report_equity_month_key(std::int64_t time_ms) const {
        // An out-of-domain no-curve attempt is unpublishable: the monthly
        // fold requests whole-report recovery. Avoid invoking the legacy
        // int month-key expression speculatively on that attempt.
        if (metrics_streaming_.no_curve && !metrics::monthly_replay_time_supported_v1(time_ms))
            return 0;
        return metrics::equity_month_key(time_ms, chart_timezone_);
    }

    // One pending lot and the preceding point's independent closing mark.
    struct CurveMarks {
        double lot_equity = 0, lot_open = 0;
        double closing_equity = 0;
        bool pending = false, sampled_lot = false;
    };
    CurveMarks curve_marks() const;
    void set_curve_marks(const CurveMarks& marks) const;
    const double* closing_equity() const;

    // Record one equity point per SCRIPT bar. ``script_bar_ts`` must be the
    // script-bar open timestamp captured BEFORE dispatch — current_bar_.timestamp
    // is overwritten by the magnifier sub-bar walk (engine_run.cpp), which would
    // make the curve differ between magnifier on/off.
    void record_equity_point(int64_t script_bar_ts) {
        record_equity_point(script_bar_ts, closing_value());
    }
    void record_equity_point(int64_t script_bar_ts, ClosingValue close) {
        take_points();
        if (!point_is_a_row()) return record_equity_point_by_mode(script_bar_ts, close);
        add_equity_row(script_bar_ts, close);
    }
    // The point of a calculation that the run's extremes count. As long as its row
    // stays in the list, it waits there until somebody asks for them.
    void record_closing_point(int64_t script_bar_ts, ClosingValue close) {
        if (!point_is_a_row()) return record_closing_point_by_mode(script_bar_ts, close);
        add_closing_row(script_bar_ts, close);
    }
    void record_closing_point_by_mode(int64_t script_bar_ts, ClosingValue close);
    void add_closing_row(int64_t script_bar_ts, ClosingValue close) {
        // Each row of a report file takes the place of the last one, so it can't wait.
        if (report_sink_state_.writer) fold_closing_equity(close.equity);
        else ++taken_.waiting;
        add_equity_row(script_bar_ts, close);
    }
    void add_equity_row(int64_t script_bar_ts, ClosingValue close) {
        auto& row = report_sink_state_.writer ? release_equity_row()
                                              : equity_curve_.points_.emplace_back();
        report_sink_state_.selected_released_extremes[2] = close.equity;
        row.time_ms = script_bar_ts;
        row.equity = close.equity;
        row.open_profit = close.open;
        metrics_streaming_.receipt_final = false;
        if (position_side_ != PositionSide::FLAT) ++bars_in_market_;
    }
    // How many of the next points are one row each and nothing else while no order
    // fills. add_equity_row_at makes such a point out of the bar's close and one mark
    // for all of them, and asks neither the book nor the driver. A table of rates has
    // no such points, unless the caller knows that the rate stands for them all. A
    // report file takes any number of them. A write can fail there, at the same point
    // as ever.
    std::size_t equity_rows_left(bool rate_stands = false) const {
        if (!point_is_a_row() || !(rate_stands || account_currency_fx_timestamps_.empty())) return 0;
        return report_sink_state_.writer ? std::numeric_limits<std::size_t>::max()
                                         : equity_curve_.capacity() - equity_curve_.size();
    }
    void add_equity_row_at(int64_t script_bar_ts, double bar_close, const ClosingMark& mark) {
        add_closing_row(script_bar_ts, mark.at(bar_close));
    }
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
    bool point_is_a_row() const {
        const auto& sink = report_sink_state_;
        return active_equity_report_mode_ != ReportMode::SUMMARY_ONLY && !metrics_streaming_.no_curve
            && !metrics_streaming_.fold
            && !(static_cast<std::uint32_t>(pending_equity_report_mode_) & report_replay_flag)
            && sink.selected_released_extremes[3] == 0.0 && !equity_curve_.empty()
            && (sink.writer || sink.equity_scratch
                ? sink.writer && sink.equity_scratch && !sink.selected_equity_stream
                    && broker_state_hashes_.empty()
                : equity_curve_.size() < equity_curve_.capacity());
    }
    [[gnu::noinline]] void record_equity_point_by_mode(int64_t script_bar_ts, ClosingValue close) {
        // M05/M06 may have edited the preceding held slot since its append.
        // Consume that edit BEFORE either storage path releases the point.
        if (metrics_streaming_.fold) sync_metrics_streaming_held_v1();
        const bool summary = active_equity_report_mode_ == ReportMode::SUMMARY_ONLY
            || metrics_streaming_.no_curve;
        // Only a sink's writer has a prior point to release.
        if (summary || !report_sink_state_.writer ? equity_curve_.empty() : prepare_equity_point())
            first_bar_open_ = current_bar_.open;
        const auto p = sample_equity_point(script_bar_ts, close);
        if (summary) {
            if (!equity_curve_.empty()) {
                // The point's month stands as long as its time does.
                const auto& held = equity_curve_.back();
                const auto* kept = summary_equity_fold_.held_point();
                summary_equity_fold_.replace_last(held, kept && kept->time_ms == held.time_ms
                    ? summary_equity_fold_.held_month_key() : report_equity_month_key(held.time_ms));
            }
            summary_equity_fold_.fold(
                p, report_equity_month_key(p.time_ms),
                true, position_side_ != PositionSide::FLAT);
            if (equity_curve_.empty()) equity_curve_.points_.push_back(p);
            else equity_curve_.points_.back() = p;
            summary_equity_snapshot_valid_ = summary_equity_ratios_ready_ = false;
            summary_equity_ratios_.reset();
        } else {
            store_equity_point(p);
        }
        if (metrics_streaming_.fold) {
            metrics_streaming_.fold->append(
                p, report_equity_month_key(p.time_ms));
            ++metrics_streaming_.points;
            metrics_streaming_.receipt.stop_boundary.completed_marks = metrics_streaming_.points;
            metrics_streaming_.receipt.stop_boundary.kind =
                metrics::MetricsStopBoundaryKindV1::CompletedMark;
        }
        metrics_streaming_.receipt_final = false;
        if (position_side_ != PositionSide::FLAT) ++bars_in_market_;
    }

    // --- Trade history accessors (for strategy.closedtrades.*) ---
    std::optional<std::size_t> closed_trade_index(int index) const {
        if (index >= 0 && static_cast<std::size_t>(index) < trades_.size())
            return static_cast<std::size_t>(index);
        trades_.check_not_released();
        return std::nullopt;
    }
    const PyramidEntry* open_trade_lot(int index) const {
        if (position_side_ == PositionSide::FLAT || index < 0
            || static_cast<std::size_t>(index) >= pyramid_entries_.size()) return nullptr;
        return &pyramid_entries_[static_cast<std::size_t>(index)];
    }
    double closed_trade_profit(int index) const {
        if (index >= 0 && index < (int)trades_.size())
            return trades_.pnl_at(index);
        return trades_.unavailable_read(0.0);
    }
    double closed_trade_profit_percent(int idx) const {
        if (idx < 0 || idx >= (int)trades_.size()) return trades_.unavailable_read(std::numeric_limits<double>::quiet_NaN());
        return trades_.pnl_pct_at(idx);
    }
    double closed_trade_commission(int idx) const {
        if (idx < 0 || idx >= (int)trades_.size()) return trades_.unavailable_read(std::numeric_limits<double>::quiet_NaN());
        return trades_.commission_at(idx);
    }
    int closed_trade_entry_bar_index(int idx) const {
        if (idx < 0 || idx >= (int)trades_.size()) return trades_.unavailable_read(na<int>());
        return trades_.entry_bar_index_at(idx);
    }
    int closed_trade_exit_bar_index(int idx) const {
        if (idx < 0 || idx >= (int)trades_.size()) return trades_.unavailable_read(na<int>());
        return trades_.exit_bar_index_at(idx);
    }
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
        if (idx < 0 || idx >= (int)trades_.size()) return trades_.unavailable_read(uint64_t{0});
        return trades_.entry_incarnation_at(idx);
    }
    double closed_trade_entry_price(int idx) const {
        if (idx < 0 || idx >= (int)trades_.size()) return trades_.unavailable_read(std::numeric_limits<double>::quiet_NaN());
        return trades_.entry_price_at(idx);
    }
    double closed_trade_exit_price(int idx) const {
        if (idx < 0 || idx >= (int)trades_.size()) return trades_.unavailable_read(std::numeric_limits<double>::quiet_NaN());
        return trades_.exit_price_at(idx);
    }
    int64_t closed_trade_entry_time(int idx) const {
        if (idx < 0 || idx >= (int)trades_.size()) return trades_.unavailable_read(int64_t{0});
        return trades_.entry_time_at(idx);
    }
    int64_t closed_trade_exit_time(int idx) const {
        if (idx < 0 || idx >= (int)trades_.size()) return trades_.unavailable_read(int64_t{0});
        return trades_.exit_time_at(idx);
    }
    double closed_trade_size(int idx) const {
        if (idx < 0 || idx >= (int)trades_.size()) return trades_.unavailable_read(std::numeric_limits<double>::quiet_NaN());
        return trades_.is_long_at(idx) ? trades_.qty_at(idx) : -trades_.qty_at(idx);
    }
    double closed_trade_max_runup(int idx) const {
        if (idx < 0 || idx >= (int)trades_.size()) return trades_.unavailable_read(0.0);
        return trades_.max_runup_at(idx);
    }
    // Percent excursions: trade.max_runup / max_drawdown are stored in
    // account currency (× pointvalue, see build_close_trade_with_costs), so the entry
    // cost denominator must be in currency too (entry × qty × pointvalue).
    // pointvalue=1 cancels out and matches the legacy ratio bit-for-bit.
    double closed_trade_max_runup_percent(int idx) const {
        if (idx < 0 || idx >= (int)trades_.size()) return trades_.unavailable_read(0.0);
        double cost = trades_.entry_price_at(idx) * trades_.qty_at(idx) * syminfo_.pointvalue;
        return (cost > 0.0) ? (trades_.max_runup_at(idx) / cost) * 100.0 : 0.0;
    }
    double closed_trade_max_drawdown(int idx) const {
        if (idx < 0 || idx >= (int)trades_.size()) return trades_.unavailable_read(0.0);
        return trades_.max_drawdown_at(idx);
    }
    double closed_trade_max_drawdown_percent(int idx) const {
        if (idx < 0 || idx >= (int)trades_.size()) return trades_.unavailable_read(0.0);
        double cost = trades_.entry_price_at(idx) * trades_.qty_at(idx) * syminfo_.pointvalue;
        return (cost > 0.0) ? (trades_.max_drawdown_at(idx) / cost) * 100.0 : 0.0;
    }

    // --- Direction accessors ---
    std::string closed_trade_direction(int idx) const {
        if (idx < 0 || idx >= (int)trades_.size()) { trades_.check_not_released(); return {}; }
        return trades_.is_long_at(idx) ? "long" : "short";
    }
    std::string open_trade_direction(int idx) const {
        if (position_side_ == PositionSide::FLAT || idx < 0 || idx >= (int)pyramid_entries_.size()) return "";
        return (position_side_ == PositionSide::LONG) ? "long" : "short";
    }

    // --- Open position trade accessors (strategy.opentrades.*) ---
    double open_trade_profit(int idx) const;
    double open_trade_profit_percent(int idx) const;
    double open_trade_commission(int idx) const;
    int open_trade_entry_bar_index(int idx) const;
    std::string open_trade_entry_comment(int idx) const;
    std::string open_trade_entry_id(int idx) const;
    void visit_open_trade_entry(int idx, report::TradeTextV1 field,
            const std::function<void(std::string_view)>& emit, std::size_t window) const;
    std::unique_ptr<report::TradeSourceV1> closed_text_source() const {
        return trades_.retained_trade_source();
    }
    double open_trade_entry_price(int idx) const;
    int64_t open_trade_entry_time(int idx) const;
    double open_trade_size(int idx) const;
    double open_trade_max_drawdown(int idx) const;
    double open_trade_max_drawdown_percent(int idx) const;
    double open_trade_max_runup(int idx) const;
    double open_trade_max_runup_percent(int idx) const;

    std::string position_entry_name() const {
        if (position_side_ == PositionSide::FLAT || pyramid_entries_.empty()) return "";
        return pyramid_entries_.back().entry_id;
    }

    double max_drawdown_percent() const {
        return (initial_capital_ > 0.0) ? (max_drawdown_ / initial_capital_) * 100.0 : 0.0;
    }

protected:
    struct NativeSettlementStage;
    struct NativeSettlementRows;
    // `unit`: what the units of the stage are counted in.
    void finish_native_settlement_stage(NativeSettlementStage& stage, const execution::Fill& fill,
                                        const order_action::SizeStep& unit) const;
    execution::SettlementInspection inspect_native_settlement_stage(
        const NativeSettlementStage& stage, const execution::Fill& fill) const;
    execution::AccountEffectProjection project_native_settlement_stage(
        const NativeSettlementStage& stage, const execution::Fill& fill) const;
    execution::Result commit_native_settlement_stage(
        NativeSettlementStage& stage, const execution::Fill& fill,
        const execution::PhysicalExecutionContext& context);
    void build_native_settlement_close_rows(
        const NativeSettlementStage& stage, const execution::Fill& fill,
        const execution::PhysicalExecutionContext& context,
        NativeSettlementRows& rows) const;
    execution::Status prepare_native_settlement_commit(
        const NativeSettlementStage& stage, const execution::Fill& fill,
        const execution::PhysicalExecutionContext& context,
        NativeSettlementRows& rows) const;
    void preflight_native_settlement_effects(
        const NativeSettlementStage& stage, const NativeSettlementRows& rows);
    execution::Result commit_prepared_native_settlement_stage(
        NativeSettlementStage& stage, const execution::Fill& fill,
        const execution::PhysicalExecutionContext& context,
        NativeSettlementRows& rows);
    // Lets the size a fill leaves count for the largest position, unless the
    // run takes that at its host's report marks alone.
    void count_filled_position();
    void append_quoted_lot(PyramidEntry lot, double total_qty, double average_price);
    // Opens a new position cycle with `lot` as its only lot: a fresh cycle
    // id, the per-position state reset, and the stream observation recorded.
    // The position has the lot's size, or `total_qty` where it counts in other units.
    void open_quoted_position(PositionSide requested, PyramidEntry lot, double average_price,
                              std::optional<double> total_qty = {});
    // The fill at which the report's buying and holding starts. Without one it
    // starts at the first open; the kernel itself hands in none.
    void record_first_fill(double price, double fx);
    const metrics::FirstFill* first_fill() const;
    // A host can book a result of its own, trade.pnl, without spending a lot.
    // The next order is sized, tested and limited with the new equity.
    // With a script, a booked loss counts for the daily loss limit at the next change of price
    // while a position is open, for the drawdown limit at the next fill that ends units, and for
    // the limit on losing days at the end of the day.
    void record_close_trade(Trade trade);
    // Quote the ticket and retain the count of all booked units.
    order_action::CommissionBasis quote_execution_commissions(
        const execution::Fill& fill, double fx, const double* closed_units, size_t count,
        double opening_units) const;
    // The Trade row a close of ``close_qty`` of ``pe`` at ``fill_price`` on
    // the current bar would record (pnl, pnl_pct, commission, excursions, bar
    // indexes), without its bookkeeping: the range-end report row.
    Trade build_close_trade_with_costs(const PyramidEntry& pe, double close_qty,
        double fill_price, bool was_long, double entry_commission,
        double exit_commission,
        const execution::PhysicalExecutionContext& context) const;
    // A terminal-row read supplies its retained answer (or the kernel model)
    // and never consults the host again.
    Trade build_close_trade_with_costs(const PyramidEntry& pe, double close_qty,
        double fill_price, bool was_long, double entry_commission,
        double exit_commission,
        const execution::PhysicalExecutionContext& context,
        const ClosedLotExcursion* retained_excursion, bool consult_excursion_hook) const;
    // The same row without its texts, as the ledger keeps it: the settlement builds it
    // here and commits it through append_closed_trade. Whoever has booked the close
    // names the price that the lot opened at and the profit. Without it the row works
    // out its own.
    TradeLedger::Numbers build_close_numbers(const PyramidEntry& pe, double entry_price,
        double close_qty, double fill_price, bool was_long, double entry_commission,
        double exit_commission,
        const execution::PhysicalExecutionContext& context,
        std::optional<double> profit = {},
        const ClosedLotExcursion* retained_excursion = nullptr,
        bool consult_excursion_hook = true) const;
    void reset_position_state_to_flat();
    // Reset ALL per-run state (trades, accumulators, position, pending orders,
    // equity extremes, risk latches, intraday/day counters, source-series
    // history) so a reused handle's run N is bit-identical to a fresh handle's
    // run 1. Preserves configuration (initial_capital_, commission_*,
    // syminfo_, inputs_) — those are set before run() and must
    // survive it. Called at the top of every
    // run() loop entrypoint. See tests/test_handle_reuse_reset.cpp.
    void reset_run_state();
    // Raw curve lookup. Which moment a price asks for is a setting of the run.
    double account_currency_fx_at(int64_t timestamp_ms) const {
        if (account_fx_identity_) return 1.0;
        // With one rate for the whole run there is no time to look up.
        return account_currency_fx_timestamps_.empty()
            ? account_currency_fx_ : supplied_account_currency_fx_at(timestamp_ms);
    }
    // Until this moment that rate stays: the next point of the curve counts from there.
    // The last moment there is when none follows.
    int64_t account_currency_fx_until(int64_t timestamp_ms) const;
    double active_account_currency_fx() const {
        return account_currency_fx_at(account_currency_fx_timestamps_.empty() ? 0 : active_fx_time());
    }
    int64_t active_fx_time() const;
    // The host's rate independently of the broker's units for this run.
    double supplied_account_currency_fx_at(int64_t timestamp_ms) const;
    // Both scalar setters mark valid rates supplied; invalid rates clear the
    // mark, restore the 1.0 fallback and return false.
    bool install_account_currency_fx_scalar(double rate) noexcept;
    // Whether a requested bar ends with its last input when that comes before the
    // usual close, by the kind of the symbol.
    bool data_end_days() const noexcept;
    // Whether it waits for that close instead: where the run says so
    // (NativeRunSpec::series_wait_for_close), and by the kind of the symbol.
    bool requests_wait_for_close() const;
    void apply_request_calendar(TimeframeAggregator&) const;
    void prepare_native_security_feeds(const Bar* input_bars, int n_input);
    void prepare_native_security_feeds(const Bar*, int, std::optional<int64_t> first_price_ms);
    void prepare_chart_day_partition(const Bar* input_bars, int n_input);
    const std::string& report_scratch_directory() const noexcept { return report_sink_state_.scratch_dir; }
    bool substitute_native_security_bar(SecurityEvalState& state, Bar& bar,
                                        bool count_miss = true);

#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    virtual bool source_aux_security_feed_enabled() const;
    virtual void source_aux_security_input_view(const Bar*& bars, int& n) const;
    bool aux_security_feed_enabled() const {
        return source_aux_security_feed_enabled();
    }
#endif

    void stream_observe_entry(const PyramidEntry& pe);
    virtual void source_stream_entry_comment(const PyramidEntry&, std::string&) const;
    void present_report_entry_comment(Trade& trade) const;
    void stream_observe_exit(size_t trade_index, const std::string& order_id);
    void stream_refresh_action_metadata(size_t first_action, size_t first_trade);

    // fill_report helpers (defined in engine_report.cpp).
    void fill_trades_section(ReportC* out) const;
    void fill_account_trades(ReportC* out) const;
    // The closed trades and, where the rows of a position still held count
    // like closes, those rows: as the presented report lists them, or as
    // marked while there is none.
    internal::ProfitSums counted_profit_sums(const ReportC* presented = nullptr) const;
    // The entry fees of a position still held, where the report takes them
    // off without a row that brings them.
    double report_paid_entry_fees() const;
    double report_net_profit(const ReportC* presented = nullptr) const;
    void account_unmarked_entries(ReportC& report) const;
    // The report's net profit is settled before any presenter or
    // equity fold, including report modes that need no presentation.
    virtual void present_report(ReportC*) const {}
    // The last word on the finished metric blocks, in every report mode.
    virtual void present_metrics(pf_metrics_t&) const {}
    // Host declaration, not an override detector: true covers the engine's
    // default presenter and is inherited by native subclasses. Any host that
    // overrides present_report MUST also override this hook: return false
    // until its exact bounded-state adapter supports non-FULL capture.
    // Eligibility must be known before begin; inheriting true does not prove
    // an arbitrary whole-array presenter eligible. A live report asks at every
    // read, under every report policy: false gives the presenter all rows.
    virtual bool report_presenter_supports_non_full() const noexcept { return true; }
    void fill_metrics_section(ReportC* out) const;
    void fill_security_diag_section(ReportC* out) const;
    void fill_trace_section(ReportC* out) const;

    // Every setter calls this first. A setting that comes during a run fails the run and
    // throws. A host whose setters mean something else then says so here.
    virtual void guard_native_mutation(const char* operation);
    SettingEdits* pending_settings();
    void install_instrument_metadata(const std::string& key, double value);
    bool accepts_account_currency_fx() const {
        return stream_phase_ != StreamPhase::REALTIME && !stream_warmup_mode_;
    }

    // Install a setting now, or keep it until the run that owns the settings is
    // over. Both are defined in src/setting_edits.hpp, for the engine's own sources.
    template<class Install, class... Values>
    auto write_setting(SettingTarget target, Install install, Values&&... values);
    template<class T, class Value>
    void assign_setting(const char* name, T& field, Value&& value);

    // A successful write either installed this value or copied it into
    // the run's edit list. Reading the live map cannot confirm a queued edit.
    bool write_input(const std::string& key, const std::string& value);

    struct ExecutionConsumerSlot {
        bool native = false;
        mutable std::unique_ptr<IExecutionConsumer> ptr;
        ExecutionConsumerSlot() = default;
        ExecutionConsumerSlot(const ExecutionConsumerSlot& other) noexcept
            : native(other.native) {}
        ExecutionConsumerSlot& operator=(const ExecutionConsumerSlot& other) noexcept {
            if (this != &other) {
                native = other.native;
                ptr.reset();
            }
            return *this;
        }
        ExecutionConsumerSlot(ExecutionConsumerSlot&& other) noexcept : native(other.native) {
            other.ptr.reset();
        }
        ExecutionConsumerSlot& operator=(ExecutionConsumerSlot&& other) noexcept {
            if (this != &other) {
                native = other.native;
                ptr.reset();
                other.ptr.reset();
            }
            return *this;
        }
    };
    ExecutionConsumerSlot execution_consumer_slot_;

public:
    virtual ~BacktestEngine();
    int execution_contract() const;
    bool native_bound() const;
    virtual void on_bar(const Bar& bar) = 0;

    // All run() overloads preflight the entire chart array before modifying
    // configuration, resetting state, preparing scripts or dispatching bars.
    // Require n >= 0, a non-null pointer when n > 0, finite enclosed OHLC,
    // volume that is finite >= 0 or NaN (unavailable), and strictly increasing
    // timestamps with representable positive int64 deltas. Finite signed/zero
    // prices, off-grid prices and gaps are structurally admitted, without a
    // guarantee about their financial or extreme-calendar arithmetic.
    // Rejection sets last_error() and preserves state except entry-time error,
    // run-status and abort bookkeeping. n == 0 retains empty-new-run semantics.
    // Processing exceptions after preflight do not imply state rollback.
    void run(const Bar* bars, int n);

    void run(const Bar* input_bars, int n_input,
             const std::string& input_tf,
             const std::string& script_tf,
             int bar_magnifier = -1,  // 0: off, positive: on, negative: not given
             int magnifier_samples = 4,
             MagnifierDistribution magnifier_dist = MagnifierDistribution::ENDPOINTS);

#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
    // Copies a finer request.security-only feed for subsequent historical
    // runs. n == 0 clears it. Validation that depends on native chart bars is
    // intentionally deferred to run(), where failures reach last_error().
    virtual bool set_aux_security_feed(const Bar* bars, int n,
                               const std::string& input_tf);
    // The same feed without a copy: the caller keeps the rows alive and
    // unchanged until the feed is replaced or cleared.
    virtual bool set_aux_security_feed_borrowed(const Bar* bars, int n,
                                                const std::string& input_tf);
    // Copies a second feed, finer than the one above (aux_finer_feed.hpp),
    // for subsequent historical runs. n == 0 clears it.
    virtual bool set_aux_security_finer_feed(const Bar* bars, int n,
                                             const std::string& input_tf);
#endif

    // Copies the exchange's own bars of one higher timeframe for the
    // request.security evaluators that request exactly it (see
    // strategy_set_native_security_feed in pineforge.h). n == 0 clears that
    // timeframe's feed. Routing is built per run once the evaluators exist.
    bool set_native_security_feed(const std::string& timeframe,
                                  const Bar* bars, int n);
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
    // Whether the last run built the chart symbol's native daily partition
    // (an intraday chart with a native "D" feed installed).
    bool chart_day_partition_installed() const {
        return !chart_day_partition_.empty();
    }

    // Another symbol's bars, facts and recorded request values, for a source
    // host whose request sites name them (strategy_set_symbol_feed and its
    // three siblings in pineforge.h). These are that host's doors: the kernel
    // base keeps none of it and answers false without a word, as it does for
    // set_aux_security_feed. A host with no source layer installs another
    // instrument's bars in its run spec (NativeRunSpec::instrument_feeds).
    virtual bool set_symbol_feed(const std::string& key, const std::string& timeframe,
                                 const Bar* bars, const int64_t* close_ms, int n);
    virtual bool set_symbol_feed_column(const std::string& key, const std::string& timeframe,
                                        const std::string& name, const double* values, int n);
    virtual bool set_symbol_facts(const std::string& key, const std::string& field,
                                  const std::string& value);
    virtual bool set_recorded_series(const std::string& key, const int64_t* chart_open_ms,
                                     const double* values, int n);
    // Copies the chart's own bars for a source host whose input is finer than
    // the chart (strategy_set_chart_bars in pineforge.h). n == 0 clears them.
    // The kernel base keeps none and answers false, as above.
    virtual bool set_chart_bars(const Bar* bars, int n);

    // Execute confirmed historical bars, then keep this exact instance alive
    // for realtime trade updates. The warmup feed must contain at least one
    // complete input-timeframe bar. Normalized ticks begin at or after the next
    // input bar's open. A later tick or stream_advance_time() can close the
    // forming bar. An interval without ticks is a bar only if the run says so.
    bool stream_begin(const Bar* warmup_bars, int n_warmup,
                      const std::string& input_tf,
                      const std::string& script_tf = "");
    // Confirmed bars use the batch's OHLC broker kernel. The first tick/bar locks the
    // input mode; mixing them is rejected, and so is a missing in-session bar. None is
    // missing in a closed session or before the time last given to stream_advance_time().
    bool stream_push_bar(const Bar& bar);
    bool stream_push_tick(const TradeTick& tick);
    // A live calculation happened at this price and time; the standing book is evaluated over the prices since the previous one.
    bool stream_push_calculation(double price, int64_t timestamp_ms);
    bool stream_push_ticks(const TradeTick* ticks, int n);
    bool stream_push_c_ticks(const pf_trade_tick_t* ticks, int n);
    bool stream_advance_time(int64_t timestamp_ms);
    // End the stream. A trailing script bar whose session has closed by the
    // calendar is completed, as a batch run completes it at its end, when the
    // stream received realtime input or finalize_partial_input_bar is true. The
    // time last said decides, also where its last inputs are missing or had no trade.
    // Any other input bar still forming is completed only with true, else left open.
    bool stream_end(bool finalize_partial_input_bar = false);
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
    // Observable broker + stream cursors/forming bars, not a serialization of
    // arbitrary strategy members. Deterministic strategy code is required.
    uint64_t stream_state_hash() const;

    // Install an effective-time FX curve (account-currency units per one unit
    // of symbol quote currency). Points are copied and must have strictly
    // increasing epoch-ms timestamps plus positive finite rates. The latest at
    // or before a price's moment applies (NativeRunSpec::account_fx_at_bar_open).
    // Passing n=0 clears the curve and restores the scalar metadata fallback.
    bool set_account_currency_fx_series(const int64_t* timestamps_ms,
                                        const double* rates, int n);

    // Install the host's scalar account-currency FX rate: account-currency
    // units per one unit of the symbol's quote currency. When conversion is
    // needed this rate applies wherever no curve point is active.
    // A finite positive rate is installed and marked as supplied by the host,
    // 1.0 included: an explicit 1.0 is host data, the default 1.0 is not.
    // Any other value restores the 1.0 fallback, clears the mark and returns
    // false. Run configuration, like the curve: false and nothing changed once
    // a stream's warmup has begun. The "account_currency_fx" metadata key
    // uses the same rate validation when the host installs the value.
    bool set_account_currency_fx_scalar(double rate);
    // Whether the host supplied the rate supplied_account_currency_fx_at(at_ms)
    // answers: an explicit scalar, or a curve point effective at or before
    // at_ms. False where only the 1.0 fallback would answer, which includes
    // every instant before a curve's first point when no scalar was supplied.
    // A host that keeps rates by pairs of currencies answers for those as well.
    virtual bool has_account_currency_fx_at(std::int64_t at_ms) const noexcept;
    // The rates of one pair, `to` units for one unit of `from`, for a source
    // host whose scripts convert between currencies (strategy_set_currency_rate_series
    // in pineforge.h). The kernel knows the two currencies of its own rate only:
    // its base keeps no pair and answers false, as it does for set_symbol_feed.
    virtual bool set_currency_rate_series(const std::string& from, const std::string& to,
                                          const std::int64_t* times, const double* rates,
                                          std::int64_t count);

    void run(const Bar* input_bars, int n_input,
             const std::string& input_tf,
             const std::string& script_tf,
             const std::unordered_map<std::string, std::string>& inputs,
             const SymInfo& syminfo,
             // Opaque host-override handle: the kernel only forwards it to
             // prepare_native_begin() as NativeBeginArgs::overrides_opaque
             // and never dereferences it. A host layer that defines its own
             // override record passes its address and casts it back there.
             const void* overrides = nullptr,
             int bar_magnifier = -1,  // 0: off, positive: on, negative: not given
             int magnifier_samples = 4,
             MagnifierDistribution magnifier_dist = MagnifierDistribution::ENDPOINTS);

    int trade_count() const { return (int)trades_.size(); }
    Trade get_trade(int i) const { return trades_.read(static_cast<std::size_t>(i)); }
    // Read-only run diagnostics, outside reports and broker-state hashes.
    int report_cache_stats(std::uint64_t* resident_bytes,
                           std::uint64_t* allocation_bypass_count) const noexcept;
    // The same closed rows under the `closed_trade_*` name a host reads them
    // by (RP6). The per-field `closed_trade_*` family below stays protected
    // Pine plumbing: one owning row value answers all of it, and a host
    // that owns its report needs the row, not twenty wrappers. Range-end
    // report rows are NOT here — report_trade_count() / get_report_trade()
    // below span both spaces. Index against closed_trade_count(); reads below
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
    // A range-end row is rebuilt from its terminal lot mark on every value read.
    Trade get_report_trade(int i) const {
        return presented_closed_trade(static_cast<std::size_t>(i));
    }
    // A borrowed report row lasts until the next ledger read. C strings
    // are published separately until the next run or handle destruction.
    const Trade& materialize_report_trade(int i) const;
    // Why a report row closed, from the row's own recorded facts; the report
    // index form below adds the row-space bounds. Kept together so a caller
    // holding a row value does not need a reference into the row space.
    static int classify_report_close_cause(const Trade& row);

    // ABI v4 live-runtime surface (task 9): classify why a REPORT-row
    // closed trade exited -- report-row scope (spans trades_ then
    // range_end_trades_, like get_report_trade above), so this cannot reuse
    // the existing protected closed_trade_* names below (strategy.
    // closedtrades.* scope: trades_ only, std::string returns). 0 UNKNOWN
    // (bad index), 1 SCRIPT, 2 BRACKET, 3 MARGIN_CALL, 4 INTRADAY_LOSS_CAP,
    // 5 INTRADAY_FILL_CAP, 6 RANGE_END. Defined in engine_trade_accessors.cpp;
    // see strategy_closed_trade_close_cause (pineforge.h) for the exact
    // derivation order.
    int closed_trade_close_cause(int i) const;

    // --- Position-size extremes (strategy.max_contracts_held_*) ---
    double max_contracts_held_all() const { return max_contracts_held_all_; }
    double max_contracts_held_long() const { return max_contracts_held_long_; }
    double max_contracts_held_short() const { return max_contracts_held_short_; }

    // --- Even-trade count (strategy.eventrades) ---
    int eventrades() const { return eventrades_count_; }

    void fill_report(ReportC* out) const;
    static void free_report(ReportC* report);

    // Report envelope v1 (include/pineforge/report_mode.h). Select before
    // execution; inspect the returned status constant (PF_REPORT_MODE_ACCEPTED
    // on success). Rejection is atomic. SUMMARY_ONLY must never fall back to
    // FULL.
    //
    // SUMMARY_ONLY and STREAMED keep the logical trade total and the exact
    // folds, and return no resident TradeC array: trade rows are rebuilt one
    // at a time from the closed ledger and the terminal lot mark.
    int set_report_mode_v1(ReportMode mode);
    // Streaming-ratio report-only routing and diagnostics.
    // New engines default to streaming Sharpe On. Explicit Off keeps the
    // exact curve route when SharpeBar is needed; Returns always keeps it.
    // Preferences apply at the next begin; an existing receipt stays bound
    // to the configuration of the attempt it describes.
    metrics::MetricsStreamingStatusV1 set_metrics_streaming_v1(
        metrics::StreamingSharpeV1, metrics::MetricsNeedMaskV1);
    // The receipt also observes the final metric equity mark when nonempty;
    // this observation never participates in the planned extent's identity.
    metrics::MetricsStreamingStatusV1 metrics_extent_receipt_v1(
        metrics::MetricsExtentReceiptV1*) const;
    metrics::MetricsStreamingStatusV1 admit_metrics_plain_v1(
        const MetricsPlainInputsV1&, const metrics::MetricsExtentPlanV1&,
        metrics::MetricsExtentReceiptV1*);
    // Recovery is a separate host proof, never implied by PLAIN. A prepared
    // no-curve adapter MUST resolve a LegacyRerun receipt before publication;
    // that speculative attempt exposes no owning report until resolution.
    metrics::MetricsStreamingStatusV1 prepare_metrics_streaming_v1(
        const metrics::MetricsStreamingConfigV1&,
        const metrics::MetricsExtentPlanV1&);
    // Initialize metadata.struct_size/version before reading. A successful
    // read assembles through fill_report; without an execution observer or selected generation, FULL and STREAMED present on every read; the first STREAMED read after a completed run writes the sink.
    // Release the owned payload with free_report(&out->report).
    int fill_report_envelope_v1(ReportEnvelopeV1* out) const;

    // Returns the error message captured by the most recent run() if it
    // failed, or an empty string if the run completed normally. Cleared at
    // the start of every run(). The C ABI exposes this via
    // strategy_get_last_error().
    const std::string& last_error() const { return last_error_; }

    // Per-input override (title -> serialized value). A source host holds
    // inputs, overrides and instrument facts for the whole run, including
    // stream warmup and gaps between pushes. Plain writes during that time
    // apply in call order at exit, before the next run. Reads see only the
    // current run's settings until then. Native mutation guards still apply.
    void set_input(const std::string& key, const std::string& value) {
        (void)write_input(key, value);
    }
    void clear_inputs();
    void set_trade_start_time(int64_t timestamp_ms);

    // Set the chart's display timezone. Keep it separate from the
    // symbol's exchange timezone so changing the display does not move
    // bars between the hours or days a script uses for calculations.
    //
    // The two settings serve different purposes:
    //   * ``chart_timezone_`` tells the chart how to display a timestamp.
    //   * ``syminfo_.timezone`` tells the script which local time that
    //     timestamp represents at the exchange. It defaults to UTC until
    //     the feed supplies the exchange timezone via set_syminfo_timezone.
    //
    // As recorded on TradingView, Pine chooses the timezone from the
    // expression:
    //   * Bare ``hour``, ``minute`` and ``dayofweek`` read the current
    //     bar's opening time in the exchange timezone.
    //   * ``hour(time)``, ``minute(time)`` and ``dayofweek(time)`` use
    //     the same timezone for the timestamp passed to them.
    //   * ``hour(time, tz)`` uses the explicit ``tz`` for that call.
    //     It does not change either setting.
    //
    // For example, take a symbol that trades 24x7 in UTC and a chart
    // displayed in Asia/Hong_Kong (UTC+8). At midnight UTC:
    //   * The chart shows 08:00.
    //   * ``hour`` and ``hour(time)`` both return 0.
    //   * ``hour(time, "Asia/Hong_Kong")`` returns 8.
    //
    // A script that groups bars by ``hour`` therefore counts this bar
    // in the midnight bucket, even when the display reads 08:00.
    void set_chart_timezone(const std::string& tz);
    const std::string& chart_timezone() const { return chart_timezone_; }

    // --- Symbol metadata injection (data feed → syminfo.*) ---
    // The exchange timezone + session feed session.ismarket / time(session)
    // predicates. They default to UTC / 24x7 (crypto); a data feed pushes
    // the real values via these setters before run().
    //
    // The source-layer intraday cap consumes a valid explicit session and this
    // timezone through its risk-day policy. Other risk-day rules keep
    // chart_timezone_, as do continuous/unconfigured order-counter clocks;
    // the existing crypto-on-shifted-chart contract therefore remains intact.
    void set_syminfo_timezone(const std::string& tz);
    void set_syminfo_session(const std::string& s);
    // ``syminfo.type`` ("crypto" default; "forex" / "stock" / "futures" /
    // "index" / "fund" / "cfd" per TradingView). Scripts branch on it for
    // instrument conventions — the canonical one being the pip size
    // (``syminfo.type == "forex" ? 0.0001 : syminfo.mintick``), which on a
    // 5-digit FX symbol under the crypto default computed every pip-scaled
    // stop/target 10x too tight (finding 454). Empty is ignored.
    void set_syminfo_type(const std::string& t);
    // Empty values and invalid session kinds leave the previous value in place. A key the kernel keeps no member for goes to the host (set_host_symbol_string).
    bool set_syminfo_string(const std::string& key, const std::string& value);
    bool add_session_correction(std::int32_t date, const char* session);
    bool add_session_holiday(std::int32_t date);
    // Runtime syminfo injection (by design — the engine stores no instrument
    // metadata of its own; the harness supplies it per run). mintick drives the
    // directional fill snap + slippage*tick economics; pointvalue is the
    // futures $-per-point multiplier applied to every money path (realized
    // PnL + excursions, open profit / equity, percent/cash sizing, percent
    // commission notionals, margin check — see tests/test_pointvalue.cpp).
    // Both default to crypto/equity values (0.01 / 1.0) and only matter when the
    // harness sets a non-default instrument.
    void set_syminfo_mintick(double m);
    // An optional price-banded tick table (issue #1189), for any market:
    // `threshold_count` ascending thresholds and `threshold_count + 1` ticks,
    // the tick below each threshold and then the tick at and above the last
    // (PriceTickTable). Installing it does not change the declared tick.
    // A count of zero removes the table. An invalid table is refused whole
    // and the one already held stays.
    [[noreturn]] static void refuse_price_tick_table(const std::string& why);
    void set_price_tick_table(const double* thresholds, const double* ticks,
                              int threshold_count);
    const PriceTickTable& price_tick_table() const { return syminfo_.tick_table; }
    void set_syminfo_pointvalue(double pv);

    virtual void set_syminfo_metadata(const std::string& key, double value);

    // Returns the script's active timeframe string (e.g. "15" for 15-minute,
    // "D" for daily). Backs timeframe.main_period in generated Pine v6 code.
    const std::string& main_period() const { return script_tf_; }

    // Host run-mode overrides behind the frozen C setters
    // strategy_set_realtime_tail / strategy_set_probe_suppress_tail_logic
    // (pineforge.h). The kernel keeps no forming-tail state of its own: a
    // batch is complete input and the forward path is the stream, so
    // "the last fed bar is still forming" and "run only the broker steps on
    // the last bar" are a host's live-probe protocol, not a kernel mode. A
    // host that models one (source::PineStrategyHost, for the live runner's
    // probe / settle cycle) overrides both, owns the state and answers true.
    // The kernel default keeps the C ingress contract these setters always
    // had on a bare host -- accepted before begin, guarded like every other
    // setter, and inert (no kernel path ever read the flags on a native
    // host) -- so it stores nothing, leaves last_error() untouched and
    // answers false, meaning "no such mode here". The source-runtime extraction: the flags
    // were BacktestEngine members until then.
    virtual bool set_realtime_tail(bool on, int horizon_bars);
    virtual bool set_probe_suppress_tail_logic(bool on);

    // Force this run's intrabar path order (ABI v4 live-runtime surface,
    // task 4): 0 AUTO (the unchanged |H-O| vs |O-L| rule), 1 HIGH_FIRST
    // (O -> H -> L -> C), 2 LOW_FIRST (O -> L -> H -> C). Any other value is
    // refused with a typed setting error. A live probe runs the SAME forming
    // bar under both forced orders and keeps only the fills that agree between the two --
    // a fill that depends on which leg TradingView's own still-forming bar
    // will resolve to is path-dependent and must be suppressed rather than
    // guessed.
    // Persistent configuration, like set_realtime_tail -- stays set until a
    // caller passes mode=0. It only stores the mode: a native-bound source
    // provider projects it into NativeRunSpec::path_order at begin (a bare
    // native host declares that field itself), and the native driver walks
    // the spec field, handing the declared order to the intrabar sampler
    // itself (internal::sample_price_path_ordered).
    // Default AUTO (mode=0): every historical run stays byte-identical to
    // before this flag existed.
    void set_path_order(int mode);

    // Compute a deterministic, order-independent
    // FNV-1a 64 hash over every piece of broker state that decides the next
    // bar's fills (position, book, pyramid lots, trail scalars, cycle/
    // intraday/risk latches, frozen sizing, equity sums). Two engines with
    // equal broker state hash equally regardless of unordered-container
    // insertion history; any difference in that state changes the hash.
    // Implemented in engine_state_hash.cpp; coverage of the marked
    // broker-state region(s) below (grep this file for "broker-state") is
    // enforced by scripts/check_broker_state_hash_coverage.py.
    uint64_t broker_state_hash() const;

    // Phase-independent digest over the ordered orders and fills only (live
    // working orders, order/fill lifecycle history, open filled lots, and
    // closed trades). Deliberately omits run phase, completion tag, and stream
    // transport state so a stream and a replay over identical bars hash equal.
    uint64_t order_fill_digest() const;

    // The live position's volume-weighted average entry price
    // (position_entry_price_; 0 when flat -- the engine keeps 0 there, the
    // C ABI reports NaN when flat), its cycle id (position_cycle_seq_; 0
    // when flat, a fresh nonzero id per open/reversal, kept across
    // same-direction adds) and its best price since it was opened: the
    // highest of a long, the lowest of a short (NaN when flat).
    double position_avg_price() const { return position_entry_price_; }
    int64_t position_cycle_seq() const { return position_cycle_seq_; }
    double trail_best_price() const { return observe_trail_best_price_v1(); }
    // ABI v4 live-runtime surface (task 9): public forwarders for the C
    // ABI, which -- being extern "C" free functions -- cannot reach the
    // protected signed_position_size() / current_equity() above.
    // signed_position_size() is strategy.position_size (freeze-aware:
    // reads the pre-close position while a same-bar POOC close is frozen).
    // current_equity() is initial capital plus realized net profit
    // (strategy.initial_capital + strategy.netprofit). NOT Pine's
    // strategy.equity, which adds open profit on top of this (see the
    // sizing_equity formula and the equity-curve remark below, both
    // current_equity() + open_profit(...)).
    double initial_capital() const;
    virtual double live_position_size() const {
        if (position_side_ == PositionSide::LONG) return position_qty_;
        if (position_side_ == PositionSide::SHORT) return -position_qty_;
        return 0.0;
    }
    // Live observers get read-only views
    // of the arbitration this run's last bar decided, of the resting-order
    // book in force for the next bar and of the engine-computed derived
    // values of one resting order. Every one is a pure const read, so a run
    // is byte-identical whether or not a caller reads it. The kernel reads
    // the trail best from its book. The other observers return 0 or -1
    // unless the host overrides them. The C surface documents each value
    // (strategy_last_bar_dual_entry_path, strategy_pending_orders_len,
    // strategy_pending_order_get, strategy_pending_order_fill_qty,
    // strategy_pending_order_level_resolved,
    // strategy_pending_order_effective_levels, strategy_trail_best_price --
    // include/pineforge/pineforge.h).
    virtual int observe_last_bar_dual_entry_path_v1() const;
    virtual int observe_pending_count_v1() const;
    virtual int observe_pending_copy_v1(int index, pf_pending_order_v1_t* out) const;
    virtual int observe_probe_fill_qty(int index, double fill_price, double* qty,
                                       int* close_only, int* partition) const;
    virtual int observe_pending_level_resolved(int index) const;
    virtual int observe_pending_effective_levels(int index, double* stop,
                                                 double* limit,
                                                 double* trail_activation) const;
    virtual double observe_trail_best_price_v1() const; virtual bool set_symbol_feed_borrowed(const std::string&, const std::string&, const Bar*, const int64_t*, int) { guard_native_mutation("set_symbol_feed_borrowed"); return false; } virtual bool set_host_symbol_string(const std::string&, const std::string&) { return false; }  // a chart symbol string the kernel keeps no member for; a host that keeps it overrides
    double live_current_equity() const { return current_equity(); }
    // ABI v4 live-runtime surface (task 9): total SCRIPT bars dispatched by
    // the most recent run() (mirrors pf_report_t::script_bars_processed,
    // engine_report.cpp), including the stream warmup leg and every
    // realtime tick-driven bar after strategy_stream_begin.
    int64_t script_bars_processed() const { return diag_script_bars_processed_; }

    // ABI v4 live-runtime surface (task 6): when on, every report point
    // appends broker_state_hash() to broker_state_hashes_
    // immediately after that bar's record_equity_point() call -- under
    // KernelRecorded the execution consumer's record_script_report_point,
    // which every script calculation it delivers reaches (confirmed,
    // intrabar and aggregated bars, in a batch run and across a stream's
    // warmup and realtime legs); a host that records or marks its own report
    // points appends its own row at each -- so a completed run's recorded
    // array has one row per report point (and, under KernelRecorded, matches
    // script_bars_processed and pf_report_t::broker_state_hash_len 1:1) --
    // including on strategy_stream_fill_report, whose report is the
    // cumulative warmup + realtime run. Default off: broker_state_hashes_
    // stays empty, fill_report emits a null/zero-length array, and every
    // historical run stays byte-identical to before this flag existed.
    // reset_run_state() clears the recorded array on every run() (the
    // warmup leg of stream_begin included) regardless of this flag's
    // value; the flag itself is persistent configuration, like
    // set_realtime_tail, so it must be set BEFORE stream_begin to also
    // cover the warmup bars.
    //
    // What a row is, and what it is for. A row is the run's CONTINUATION
    // IDENTITY at that bar, not its trade outcome: broker_state_hash() is
    // broker_state_hash_from_execution_hash(continuation_hash()), so it folds
    // the kernel's broker state AND, ahead of it, the state a resume would
    // continue from. NativeRunPhase (Batch/Warmup/Realtime, readable as
    // native_state().phase) is part of that continuation on purpose, because a
    // consumer mid-warmup and one mid-realtime are not interchangeable
    // continuations. So the array is a replay check WITHIN one driving mode
    // and deliberately not across modes:
    //   * same driving -- two runs driven the same way record the same rows,
    //     and the row after bar k is the last row of a run driven the same way
    //     that ended at bar k (a batch and a stream at any warmup split);
    //   * different driving -- run(), stream_begin(warmup=1)+push and
    //     stream_begin(warmup=all) over the same bars booking the same trades
    //     record different rows from index 0; only the length identity above
    //     survives. Without subscriptions, streams share their Warmup prefix.
    //   * the broker half alone IS driving-mode invariant: factor the
    //     continuation out with broker_state_hash_from_execution_hash(fixed)
    //     and the remaining fold is identical at every bar in every driving.
    // The batch<->stream oracle is therefore the OUTCOME, not this array:
    // tests/test_native_margin_fx_roll.cpp section 8 and
    // tests/test_native_report_truth.cpp are the kernel witnesses;
    // tests/test_streaming_l4d.cpp is the source-layer companion, and
    // scripts/check_corpus_parity.sh covers the Pine adapter.
    // Both directions are pinned in tests/test_native_report_truth.cpp.
    void set_broker_state_hash_recording(bool on);

    // Toggle volume-weighted per-sub-bar sampling of the intrabar path (see
    // magnifier_volume_weighted_). Has no effect unless bar magnifier is
    // enabled.
    void set_magnifier_volume_weighted(bool on);

    // --- Runtime trace API ---
    // Default off so existing strategies pay zero cost. The validator
    // flips this on per-strategy via ``strategy_set_trace_enabled`` (the
    // FFI shim defined in c_abi.cpp) before running a backtest whose
    // per-bar values it wants to cross-reference against TradingView.
    void set_trace_enabled(bool on);
    bool trace_enabled() const { return trace_enabled_; }

    // --- Live-runtime status API (ABI v4) ---
    int last_run_status() const { return last_run_status_; }

    // Request cooperative abort of the run in progress on this handle (a
    // live runtime supersedes an in-flight probe run). Safe to call from any
    // thread; consumed by the running loop at its next bar. A request made
    // while idle is cleared at the next run() entry and is a no-op.
    void request_abort() { abort_requested_.store(true, std::memory_order_relaxed); }

    // Push a typed per-bar value into the trace buffer. Cheap when
    // disabled — a single bool branch and return. When enabled, name
    // interning amortises to a single hash lookup per call after the
    // first occurrence; the actual record is a 24-byte POD push_back.
    //
    // The bool / int overloads internally cast to double so the
    // transpiler pragma can emit a single call shape regardless of the
    // source variable's Pine type — keeping codegen rewrites trivial.
    void trace(const std::string& name, double value);
    void trace(const std::string& name, bool value)  { trace(name, value ? 1.0 : 0.0); }
    void trace(const std::string& name, int value)   { trace(name, static_cast<double>(value)); }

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
public:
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
    // false: refused (nothing declared, or a change while the host is Running);
    // last_error() says which unless it holds a failed run's error, and a
    // success leaves it as it is. A change of the flag clears the record.
    bool set_outputs_enabled(bool on);
    // The readers behind the C exports. While recording is off the record is
    // empty and the counts are 0.
    int output_series_count() const { return outputs_enabled_ ? outputs_slots_ : 0; }
    int64_t output_bars_len() const;
    bool output_bar_times_copy(int64_t from_bar, int64_t* open_ms, int64_t* close_ms,
                               int64_t capacity, int64_t* written) const;
    bool output_series_copy(int slot, int64_t from_bar, double* out, int64_t capacity,
                            int64_t* written) const;
    int output_events_len() const { return static_cast<int>(output_events_.size()); }
    // Return the caller's own copy of the event and its message, or no event for an invalid index.
    std::optional<OutputEvent> output_event_at(int index) const;
    // Borrowed until mutation; the text view includes any embedded zeroes.
    bool output_event_view(int index, OutputEvent& fields, std::string_view& text) const;
    std::size_t output_event_resident_bytes() const noexcept;
    // Drops the queued events; rows, ordinals and the sequence stay.
    void output_events_clear();
    int output_constants_count() const { return outputs_enabled_ ? outputs_constants_ : 0; }
    // NaN for na, for a value not written this run, or out of range.
    double output_constant_value(int index) const;

protected:
    // Read by generated code before each recorder call, as trace_enabled_ is.
    bool outputs_enabled_ = false;
    // Once, before the first run: the slots per row, the outputs an event may
    // name and the values kept per run. Repeating it repeats the same counts.
    // @host-seam (native_c_api.h, COVERAGE / BASE-CLASS SEAMS)
    void declare_outputs(int series_slots, int outputs, int run_constants = 0);
    // At every run's beginning (a C++ host: on_native_run_begin): an empty
    // record, the sequence from 1, every run value unwritten. Idempotent.
    // @host-seam (native_c_api.h, COVERAGE / BASE-CLASS SEAMS)
    void output_run_begin();
    // Opens the row of the bar being calculated: a new row above the last
    // row's open, the last row again (a recalculation) at an equal one; a
    // lower open throws. The writers below return at once while recording is
    // off.
    // @host-seam (native_c_api.h, COVERAGE / BASE-CLASS SEAMS)
    void output_bar(int64_t open_ms, int64_t close_ms);
    // @host-seam (native_c_api.h, COVERAGE / BASE-CLASS SEAMS)
    void output_value(int slot, double value);
    // @host-seam (native_c_api.h, COVERAGE / BASE-CLASS SEAMS)
    void output_event(int output, double value);
    // @host-seam (native_c_api.h, COVERAGE / BASE-CLASS SEAMS)
    void output_event(int output, double value, const std::string& message);
    // The run's first write of an index stores it; a later one must be equal.
    // @host-seam (native_c_api.h, COVERAGE / BASE-CLASS SEAMS)
    void output_constant(int index, double value);

private:
    void clear_output_record();
    bool output_host_running() const;
    void record_output_event(int output, double value, const std::string* message);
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
        State& edit(const BacktestEngine& engine);
        void append(const BacktestEngine&, const OutputEvent&, std::string_view);
        void rollback(const BacktestEngine&, uint64_t sequence);
    } output_events_;
    static_assert(sizeof(RecordedEvents) == sizeof(std::vector<OutputEvent>));
    uint64_t output_sequence_ = 0;               // the last sequence issued
    uint64_t output_row_seq_base_ = 0;           // its value when the last row opened
    uint64_t output_cleared_sequence_ = 0;       // the highest sequence a clear dropped
    detail::OutputColumn<uint32_t> output_ordinals_; // per output, within the last row
    detail::OutputColumn<double> output_constants_;
    detail::OutputColumn<uint8_t> output_constant_written_;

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
        explicit ReportSinkCallScope(const BacktestEngine& engine, bool is_stream = false)
            : state(engine.report_sink_state_), stream(is_stream) {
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
    int report_sink_setter_status() const;
    void release_report_scratch() noexcept;
    void begin_report_sink();
    void finish_report_sink(ReportC* out) const;
    void stage_report_sink_equity_point(const pf_equity_point_t& point) const;
    void stage_report_sink_equity_tail(const ReportC* out) const;
    void compute_report_sink_metrics(ReportC* out, std::int64_t equity_count,
                                     CacheCapacity equity_capacity) const;
    void compute_report_sink_trade_metrics(ReportC* out,
                                           const TradeC* open_rows, int count) const;
    void write_report_sink_trades(const TradeC* open_rows, int count) const;
    // Each open row starts with closed profits less
    // the entry fees of all lots still open at the end. Add only this
    // row's profit, which already includes its own entry fee.
    double total_at_mark(double pnl) const {
        return internal::close_total(trade_list_fold(), range_end_trades_.entry_fees_,
                                     losses_hold_open_fees()) + pnl;
    }
    void write_trade_total(std::size_t index, const Trade& trade, double presented_pnl) const;
    void fill_report_sink_metrics_section(ReportC* out) const;
    template<class Write> void report_sink_record(Write write) const;
    bool stream_report_sink_trace(const std::string& name, const TraceEntryC& entry);
    void reset_report_sink_outputs();
    std::int64_t report_sink_output_row() const;
    void write_report_sink_output_row() const;
    void write_report_sink_events() const;
    void retire_report_sink_output_row();
    void write_report_sink_hashes() const;
    void retire_report_sink_hashes();
    void fill_recorded_hashes(ReportC* out) const;
    void begin_report_replay();
    void finish_report_replay(const ReportC* out) const;
    void record_report_replay_close(std::size_t global);
    void record_report_replay_point(const pf_equity_point_t& point);
    void write_report_replay_equity(const pf_equity_point_t& point) const;
    void write_report_replay_trade(std::size_t global, bool terminal) const;

public:
    // The C descriptor is copied only after the lifecycle/shape checks. The
    // existing idle barrier covers begin callbacks even when the sink is OFF.
    int set_scratch_tables_v1(const pf_scratch_tables_v1* descriptor) {
        if (descriptor && (descriptor->struct_size != sizeof(*descriptor)
            || descriptor->version != 1 || descriptor->reserved != 0
            || descriptor->backend > static_cast<std::uint32_t>(
                detail::ScratchTableBackend::bounded_memory)
            || descriptor->V > 27)) return -1;
        const int status = report_sink_setter_status();
        if (status != 0) return status;
        detail::ScratchTableConfig next;
        if (descriptor) {
            next.backend = static_cast<detail::ScratchTableBackend>(descriptor->backend);
            next.manifest = {descriptor->K_q, descriptor->B_q,
                             descriptor->K_e, descriptor->B_e,
                             descriptor->K_c, descriptor->B_c,
                             descriptor->U, descriptor->B_U,
                             descriptor->V, descriptor->B_V, descriptor->R};
        }
        scratch_table_config_ = next;
        return 0;
    }
    const detail::ScratchTableConfig& scratch_table_config() const noexcept {
        return scratch_table_config_;
    }

    // Physical policy lives behind the opaque consumer, so these additive
    // methods do not change the engine's layout or virtual interface.
    int set_cache_policy_v1(const pf_cache_policy_v1* descriptor);
    void set_cache_policy(const CacheDefaults& policy);
    const CacheDefaults& cache_policy_config() const;
    const CacheDefaults& cache_policy_for_run() const;
    void set_trade_cache_policy(const TradeCachePolicy& policy);
    const TradeCachePolicy& trade_cache_policy_for_run() const;
    void set_scratch_io_policy(const ScratchIoPolicy& policy);
    int set_scratch_io_policy_v1(const pf_scratch_io_policy_v1* descriptor);
    const ScratchIoPolicy& scratch_io_policy_config() const;
    const ScratchIoPolicy& scratch_io_policy_for_run() const;

    // Gross result of a lot at an explicit mark and rate. Hosts replacing
    // a previous mark in a budget use the same arithmetic as settlement.
    double lot_profit(double entry, double mark, double units, bool is_long, double fx) const {
        const double start = accounting_price(entry);
        const double end = accounting_price(mark);
        return order_machine::position_profit(start, end, is_long ? units : -units,
                                              syminfo_.pointvalue, fx);
    }

    // The additive C ABI delegates here; receipt queries never bind a consumer.
    int set_report_sink_v1(const pf_report_sink_v1* sink);
    int set_report_sink_fd_v1(const pf_report_sink_fd_v1* sink);
    int report_sink_receipt_v1(pf_report_sink_receipt_v1* out) const noexcept;
    int report_sink_summary_v1(pf_report_sink_summary_v1* out) const noexcept;
    int report_sink_diagnostics_v1(pf_report_sink_diagnostics_v1* out) const noexcept;
    int set_report_replay_v1(const char* path, const char* run_id);
    int set_trade_totals_fd_v1(int fd);
    double raw_net_profit_sum() const noexcept { return net_profit(); }
    double report_pointvalue() const noexcept;
    // Codegen opts in only for modules that do not read closedtrades.*.
    // The policy is read where closed rows are sealed.
    void set_trade_history_streamable(bool streamable);
    bool trade_history_streamable() const { return report_sink_state_.trade_history_streamable; }

protected:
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
    void amend_report_replay_point(std::int64_t time, report::EquityBasis basis,
                                  double term) const;
    report::ReplayBalance report_replay_balance() const;
    // Begin-only source binder input. Backends copy the owner, not this
    // reference; no byte pointer is exposed to a strategy or a hot callback.
    const std::shared_ptr<detail::ScratchSlab>& scratch_tables_for_run() const noexcept {
        return scratch_table_run_.slab;
    }

    // Reports and actions read a detached row. The report space includes
    // terminal marks so a host can display both on the same bar coordinates.
    virtual Trade presented_closed_trade(std::size_t index) const {
        if (index < trades_.size()) return trades_.report_row(index);
        trades_.check_not_released();
        return range_end_trades_.marked_row(index - trades_.size());
    }

    // Each price that is walked and each closing calculation, with its rate. The report
    // measures here only if the run asks for it (NativeRunSpec::report_every_look). Only
    // then the prices of a bar on which nothing can trade come here too. No hook for programs.
    virtual void observe_native_halt(double price, double fx) {
        if (report_every_look()) fold_equity_at(price, fx);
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

    // The last point stays editable until its successor is recorded. Sinks
    // using the kernel recorder keep only this tail. Other recorders retain
    // a write batch and address older points through recorded_equity_point.
    pf_equity_point_t* last_equity_point() noexcept;
    const pf_equity_point_t* last_equity_point() const noexcept;
    // Sink execution prefix, excluding the editable held point. A selected
    // prefix starts with its anchor and contains only released window points.
    // The returned descriptor is borrowed; observing flushes pending writes.
    metrics::ScratchCurveRegion report_sink_equity_scratch_region() const;
    void store_equity_point(const pf_equity_point_t& point);
    bool prepare_equity_point(); // release the prior point; true for the first
    pf_equity_point_t& release_equity_row(); // the same for a plain row; returns its place
    void refold_equity_tail();
    void present_report_equity_tail(ReportC* out) const;
    // Keep the sealed prefix strictly booked. A position still held enters
    // once, after resuming both signed totals.
    internal::ProfitSums report_closed_profit_sums() const;
    // The closed trades alone, by their rows once a program has rewritten one. A presenter
    // that sums edited rows of a position still held starts here and adds them one by one.
    double report_closed_net_profit() const {
        const auto closed = closed_profit_rewritten() ? report_closed_profit_sums() : closed_profit_sums();
        const double paid = report_paid_entry_fees();
        return losses_hold_open_fees() ? closed.net(paid) : closed.net() - paid;
    }

    // Set by every change of native_security_feeds_ (an install, a
    // replacement or a removal, through set_native_security_feed or the
    // execution consumer's removal of its own feeds) and cleared when
    // prepare_native_security_feeds routes a run. A fixed-period read refuses
    // the run while it is set: the feed list changed after that routing.
    bool native_security_feeds_changed_ = false;

    // Optional sequence retention. The default is
    // the historical owning-array path, byte-identical to before. SummaryOnly
    // keeps one fixed ordered witness per sequence instead, so trial memory
    // does not grow with the bar, trace, row or event population. A report
    // sink streams the complete sequence externally in either mode.
public:
    int set_optional_report_mode(report_sequence::ReportMode mode);
    report_sequence::OptionalSequenceSummary optional_sequence_summary() const;

private:
    void reset_optional_sequence_witness();
    void fold_pending_hashes_into_witness() const;
    void fold_current_output_row_witness() const;
    void finalize_summary_output_row();
    static void fold_hash_leaf(report_sequence::SequenceWitness& witness,
                               std::uint64_t hash);
    static void fold_trace_leaf(report_sequence::SequenceWitness& witness,
                                std::int64_t timestamp, std::int32_t bar_index,
                                const std::string& name, double value);
    static void fold_row_leaf(report_sequence::SequenceWitness& witness,
                              std::int64_t row, std::int64_t open_ms,
                              std::int64_t close_ms, const detail::OutputColumn<double>& values,
                              std::int64_t count);
    static void fold_event_leaf(report_sequence::SequenceWitness& witness,
                                const OutputEvent& event, std::string_view message);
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

public:
    // Configure this thread's next hosts BEFORE their constructors declare
    // outputs. nullptr means unlimited; a negative value is a checked refusal.
    static int set_output_series_limit_checked(const std::int64_t* maximum,
                                               char* error, std::size_t capacity) noexcept;
    // 1: a declaration exceeded its operator limit since the last successful
    // setter; write that maximum. 0: none; -1: null destination. No allocation.
    static int output_series_limit_failure(std::int64_t* maximum) noexcept;

    // Independent of legacy security_eval_states_: registering a context from
    // an evaluator never invalidates the registry a native pump is visiting.
    RuntimeContextService& runtime_contexts() noexcept { return runtime_contexts_; }
    const RuntimeContextService& runtime_contexts() const noexcept { return runtime_contexts_; }
private:
    static std::optional<std::int64_t> default_output_series_limit() noexcept;
    // Recorder admission only, outside execution state and its hashes, like
    // the output shape and recording switch. Existing hosts keep their setting.
    std::optional<std::int64_t> max_output_series_ = default_output_series_limit();
    RuntimeContextService runtime_contexts_;

public:
    /// Release the run's closed trade ledger, report scratch, native command
    /// history and successor-root index after the last result read.
    /// An active run or stream refuses with a coded std::logic_error
    /// (setting_rejected) without changing the run.
    /// closed_trade_count() still returns the run's count. Trade row, report
    /// and journal reads refuse with engine_invariant until the next begin.
    /// Repeating the release succeeds. Published sink output and returned
    /// owning trade and event values remain available.
    void release_run_results();

    /// Set the next bounded run's live order ID limit while idle (0: no separate limit).
    int set_scratch_live_order_ids_limit(std::uint64_t limit);

protected:
    // The account that prices this run's orders, and the machine that holds its
    // lots. A result the host books itself is posted to that account too. Bind
    // both again when the run gets others. `leads`: the account can be some fills ahead of the list
    // of trades, which gets them behind their round.
    void bind_trade_account(order_machine::Account& account, const order_machine::Machine& book,
                            bool leads = false) noexcept;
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
    std::size_t direct_trade_count() const noexcept;
    // Whether a program has given a closed row another profit. The report then adds up
    // its rows as they stand; what a program reads stays as its fills have left it.
    bool closed_profit_rewritten() const noexcept;
    internal::ProfitSums read_profit_sums() const {
        return closed_profit_rewritten() ? closed_profit_sums() : report_closed_profit_sums();
    }

private:
    // Every closed row enters the trade list here. A fill has already posted
    // each cut to the account by the time its rows reach the ledger. The texts
    // go in from where they stand.
    void append_closed_trade(const TradeLedger::Numbers& numbers, const TradeLedger::Texts& texts,
                             double booked_profit, const std::string& order_id);

    // What the run's extremes are, with the low and the peak in force. The last `waiting`
    // rows of the curve are not in them yet.
    struct TakenPoints {
        metrics::EquityExtremes best;
        double low = 0.0, peak = 0.0;
        std::size_t waiting = 0;
    };
    mutable TakenPoints taken_;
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
