#pragma once

#include <pineforge/market_driver.hpp>
#include <pineforge/run_failure.hpp>

#include <cstdint>
#include <exception>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace pine::orders { struct Settings; struct Moment; }

namespace pineforge {
struct ClosedLotExcursion; // engine.hpp
class QuantityIntent;
inline namespace engine_script_run_v23 { class BrokerStateHashSink; }
namespace order_machine { struct Leg; namespace storage { template<class T> class Held; } } // order_machine.hpp
}

namespace pineforge::source {

class PineStrategyHost;
struct ExitAlertTexts;
struct PineExitLevels;
enum class PineOrderFamily : std::uint8_t;

// One strategy run on the order machine. The script's calls go in, the
// bars' prices go through, and every fill the machine reports is settled
// on the host's account at once. So the position, the equity and the list
// of trades are the host's, and everything a script reads of them works
// as before. The kernel gets no order and makes no margin call.
class OrderLink {
public:
    explicit OrderLink(PineStrategyHost& host);
    ~OrderLink();

    // The start of a run. Reads the strategy's declaration and the symbol
    // from the host. Nothing of an earlier run stays.
    void begin();

    // The end of a run, before the host adds rows for what is still open.
    // Every settled close and every open lot must come from the machine.
    // Direct trades spend no lots. A mismatch ends the run with the error
    // "fills not from the machine: <x> of <y>".
    void end();

    // The script's calls, in the order the script makes them, while one
    // of its calculations runs. The numbers are the script's own: NaN
    // where it gave none. group_kind is the script's oca_type, qty_kind
    // what qty counts: units, or for a QtyType a share of the equity or cash.
    void entry(const std::string& id, bool is_long, double limit, double stop, double qty,
               const std::string& comment, const std::string& group, int group_kind,
               int qty_kind = -1);
    void order(const std::string& id, bool is_long, double limit, double stop, double qty,
               const std::string& comment, const std::string& group, int group_kind);
    // place counts written closes from one in script order, even in a loop. With zero each entry has an
    // order of its own, and the same entry again is the same order as long as that one waits.
    void close(const std::string& entry_id, const std::string& comment, double qty,
               double percent, bool immediately, std::uint64_t place);
    void close_all(const std::string& comment = {}, bool immediately = false);

    struct Exit {
        std::string id, from_entry;
        double qty, percent;
        double limit, stop, trail_price;                   // prices
        double profit, loss, trail_points, trail_offset;   // distances in ticks
        std::string group;
        std::string comment;
        std::optional<std::string> comment_profit, comment_loss, comment_trailing;
    };
    // An exit without prices still claims units but has no working orders.
    void exit(const Exit& call);
    void cancel(const std::string& id);
    void cancel_all();

    // strategy.risk. Each unit keeps its tightest limit for this run. The account
    // compares cash and percent at the point where it checks the loss.
    void allow(bool longs, bool shorts);
    void most_units(double units);
    void most_loss_per_day(double loss, bool percent);
    void most_drawdown(double loss, bool percent);
    void most_fills_per_day(int fills);
    void most_losing_days(int days);
    template<class Number, std::enable_if_t<std::is_floating_point_v<Number>, int> = 0>
    void most_losing_days(Number days) { most_losing_days(losing_day_count(days)); }

    struct Piece {
        double open, high, low, close;
        double volume = 0; // so far, in a run that calculates at every price
    };

    // The chart supplies the date, number and risk day for every piece.
    // The path is the chart bar itself unless smaller bars take its place.
    struct ChartBar {
        double open{}, high{}, low{}, close{};
        std::int64_t time_ms; // the date every fill of this bar gets
        int index;            // the bar number every fill of this bar gets
        std::int64_t day;     // another value when another day of the risk limits begins
        std::vector<Piece> pieces{};
        double volume = 0;    // the chart bar's own
    };

    // A chart bar may arrive one price at a time. The first open() of
    // the day trades the opening round before marking the day's equity.
    struct Stamp {
        std::int64_t time_ms{};
        int index = -1; // no chart bar in progress
        std::int64_t day{};
        std::size_t piece_count = 1; // smaller bars inside; a live bar is one
    };
    // Runs the whole script once, on the prices reached so far. The last
    // calculation of a bar is the one at its close. This borrows the caller's
    // function, which has to outlive the step it is given to.
    class Calculate {
    public:
        Calculate() noexcept : function_(nullptr), call_(nullptr) {}
        template<class F, std::enable_if_t<!std::is_same_v<std::decay_t<F>, Calculate>, int> = 0>
        Calculate(F&& run) noexcept
            : function_(const_cast<void*>(static_cast<const void*>(std::addressof(run)))),
              call_([](void* function, const Piece& so_far, bool closing) {
                  (*static_cast<std::remove_reference_t<F>*>(function))(so_far, closing);
              }) {}
        void operator()(const Piece& so_far, bool closing) const {
            if (!call_) throw std::bad_function_call();
            call_(function_, so_far, closing);
        }

    private:
        void* function_;
        void (*call_)(void*, const Piece&, bool);
    };
    bool started() const;
    void start(double open, Stamp stamp);
    // Supply the calculation on each step that can call the script.
    void open(double price, const Calculate& calculate = {});
    void move(double price, const Calculate& calculate = {},
              NativePathPhase destination = NativePathPhase::None);
    void close_bar(double price, const Calculate& calculate);
    void jump_to_close(double price, const Calculate& calculate);

    // Plays one bar: these steps in the order of its path.
    void bar(const ChartBar& bar, const Calculate& calculate);

    std::optional<double> liquidation_price() const;
    std::optional<double> liquidation_tick() const;

    // How far an open trade has run up and drawn down by now: for so many
    // of its units, less their fee. opening is the entry_incarnation of the
    // host's lot. Both are zero for a trade the machine has already closed;
    // its row gets its own figures together with the fill.
    ClosedLotExcursion excursion(std::uint64_t opening, double units, double fee) const;
    // One side of it for the lot at this place of the host's list. Nothing if the
    // machine has closed it or never had it, or if it has seen no price yet.
    std::optional<double> excursion_at(std::size_t index, double units, bool gain) const;

    // Names, wishes and legs borrow from the run until its next change or its next
    // calculation. A caller can stop at one row without copying the book or allocating strings.
    struct StandingOrder {
        static constexpr double absent = std::numeric_limits<double>::quiet_NaN();
        std::string_view prefix = "", id, from_entry, comment, group;
        PineOrderFamily family{};
        int group_kind = 0;
        bool buy = false;
        bool armed = false;
        double units = absent, opening = absent, market_units = absent;
        int partition = -1; // No sizing source without an opening.
        double limit = absent, stop = absent;
        double profit_ticks = absent, loss_ticks = absent;
        double trail_points = absent, trail_price = absent, trail_offset = absent;
        double activation = absent;
        const QuantityIntent* wish = nullptr;
        double percent = absent, plan = absent, basis = absent;
        std::uint64_t place = 0;
        std::uint64_t exit_number = 0; // Only an exit attached to a lot has a number.
        const order_machine::storage::Held<order_machine::Leg>* definition = nullptr;
        std::uint64_t cover_number = 0;
        std::int32_t created_bar = -1;
        std::int32_t created_position_side = 0;
        std::int64_t created_position_cycle_seq = 0;
        double sizing_equity = absent, sizing_mark = absent, sizing_price = absent, sizing_fx = absent;
        double requested_units = absent, frozen_units = absent;
        double carry = 0;
        bool close_only = false;
    };
    int standing_orders(const std::function<bool(const StandingOrder&)>& visit) const;
    // Prices of one lot's exit share a row when their working units match.
    int pending_orders(const std::function<bool(const StandingOrder&)>& visit) const;

    void hash_state(BrokerStateHashSink&) const;
    // Same fold, returning how many notes and comments were written since the
    // last call. Each is read once, when it is written; its digest is kept.
    std::size_t hash_state_and_count_text_writes(BrokerStateHashSink&) const;

private:
    friend struct OrderLinkTest; // tests hand fills to the run directly
    friend class PineScheduler;
    friend class PineStrategyHost;
    friend class PineExecutionAdapter;
    friend class PendingIntentView;
    friend struct PineMemoryPlan;

    bool pending_order(int index, StandingOrder& row) const;
    PineExitLevels definition_prices(const StandingOrder& row) const;
    void label_opening(std::size_t index, std::string& entry_id) const;
    // What a script reads as the size of the lot at this place of the host's list, on the lot's own side. None for
    // a lot that no order of the run has opened.
    std::optional<double> size_at(std::size_t index) const;
    // The short Pine call has no written site token.
    void close(const std::string& entry_id, const std::string& comment, double qty,
               double percent, bool immediately);
    bool has_exit_target(const std::string& from_entry) const;
    // An Exit as its sender holds it. The texts are read where they lie.
    struct ExitWords {
        const std::string &id, &from_entry;
        double qty, percent;
        double limit, stop, trail_price;
        double profit, loss, trail_points, trail_offset;
        const std::string &group, &comment;
        const std::optional<std::string> &comment_profit, &comment_loss, &comment_trailing;
    };
    // The alert texts are shown nowhere. They only tell an order from the last one made.
    void exit_on_target(const ExitWords& call, const ExitAlertTexts* alerts = nullptr);
    struct Run; // src/source/order_link_run.hpp
    // Can an order that the host sends beside the script still trade ahead of what is called now? Then the call is
    // kept, since it is made again on the position that this one leaves. An exit that has no target now can have one
    // there. Where the call throws, its program has heard of it and hears no more of it.
    bool keeps_calls() const;
    // It stands beside a call while that is made, and both arguments of an exit outlive it: their words are written
    // behind the call, if they don't stand in the machine by then. A script calls its exits on every bar.
    class Kept {
    public:
        enum class Door : std::uint8_t { Host, Bracket, Link }; // whose own checks an exit has passed
        Kept() noexcept = default;
        explicit Kept(Run& run, const ExitWords* words = nullptr, const ExitAlertTexts* alerts = nullptr,
                      Door door = Door::Host) noexcept;
        Kept(const Kept&) = delete;
        Kept& operator=(const Kept&) = delete;
        ~Kept() { if (run_) end(); }
        // A successful exit may already have recorded everything in the machine. A failed
        // one needs its own row even when it threw after changing an order.
        void exit_done() noexcept { exit_done_ = true; }
        // The size of an entry can go by the equity of this moment.
        void came_at(const pine::orders::Moment& moment) noexcept { if (run_) write(moment); }
    private:
        void write(const pine::orders::Moment& moment) noexcept;
        void end() noexcept;
        Run* run_ = nullptr;
        const ExitWords* words_ = nullptr;
        const ExitAlertTexts* alerts_ = nullptr;
        std::size_t steps_ = 0;
        int thrown_ = 0;
        Door door_ = Door::Host;
        bool exit_done_ = false;
    };
    // For an exit, by any door. `target`: has_exit_target(call.from_entry).
    Kept keep_exit(const ExitWords& call, const ExitAlertTexts* alerts, Kept::Door door, bool target);

    static int losing_day_count(double days);
    const pine::orders::Settings& sizing_settings() const;
    void bind();
    // The class that a converter has made, by its table of functions. Such a script sends nothing beside its calls.
    // A program that has made a class of its own from it can.
    void generated_class(const void* functions) noexcept {
        generated_ = static_cast<const unsigned char*>(functions);
    }

    // Settlement notifies the host before the walk leaves the piece.
    int source_index() const;
    std::int64_t fill_bar_open(const int& index, std::int64_t filled) const;
    const Bar* first_source_bar(const NativeDecisionContext&, const Bar* fallback) const;
    // During Calculate, so_far.close gives the price. Equal prices can
    // still belong to different points of the chart walk.
    NativePathPhase calculation_phase() const;
    // The final return leg ends on the way to the chart print.
    void walk_piece(const Bar& piece, std::size_t index, const Calculate& calculate);
    // What a live bar has come to: a state of the chart, its end (a state too) or the run's end.
    enum class LivePoint { State, BarEnd, RunEnd };
    void live_prices(const Bar& bar, LivePoint point);
    void finish_bar();

    PineStrategyHost& host_;
    const unsigned char* generated_ = nullptr;
    std::unique_ptr<Run> run_;
};

} // namespace pineforge::source
