// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <pineforge/execution_consumer.hpp>
#include <pineforge/native_order.hpp>
#include <pineforge/native_run_spec.hpp>
#include <pineforge/order_money.hpp>

#include <utility>
#include <variant>

namespace pineforge {

struct PyramidEntry;
enum class PositionSide;

inline namespace engine_script_run_v23 {
class NativeStrategyHost;

// The shared driver binds through IExecutionConsumer. Convert at that
// boundary, before entering a run; never retain a base-class reference.
class NativeRunDispatch : public IExecutionConsumer {
public:
    void run_simple(BacktestEngine&, const Bar*, int) final;
    void run_tf(BacktestEngine&, const Bar*, int, const std::string&, const std::string&,
                int, int, MagnifierDistribution) final;
    void run_rich(BacktestEngine&, const Bar*, int, const std::string&, const std::string&,
                  const std::unordered_map<std::string, std::string>&, const SymInfo&,
                  const void*, int, int, MagnifierDistribution) final;
    bool stream_begin(BacktestEngine&, const Bar*, int, const std::string&, const std::string&) final;
    bool stream_push_bar(BacktestEngine&, const Bar&) final;
    bool stream_push_tick(BacktestEngine&, const TradeTick&) final;
    bool stream_push_ticks(BacktestEngine&, const TradeTick*, int) final;
    bool stream_advance_time(BacktestEngine&, std::int64_t) final;
    bool stream_end(BacktestEngine&, bool) final;
    bool stream_push_calculation(BacktestEngine&, double, std::int64_t);
private:
    virtual void run_simple(NativeStrategyHost&, const Bar*, int) = 0;
    virtual void run_tf(NativeStrategyHost&, const Bar*, int, const std::string&, const std::string&,
                        int, int, MagnifierDistribution) = 0;
    virtual void run_rich(NativeStrategyHost&, const Bar*, int, const std::string&, const std::string&,
                          const std::unordered_map<std::string, std::string>&, const SymInfo&,
                          const void*, int, int, MagnifierDistribution) = 0;
    virtual bool stream_begin(NativeStrategyHost&, const Bar*, int, const std::string&, const std::string&) = 0;
    virtual bool stream_push_bar(NativeStrategyHost&, const Bar&) = 0;
    virtual bool stream_push_tick(NativeStrategyHost&, const TradeTick&) = 0;
    virtual bool stream_push_ticks(NativeStrategyHost&, const TradeTick*, int) = 0;
    virtual bool stream_advance_time(NativeStrategyHost&, std::int64_t) = 0;
    virtual bool stream_end(NativeStrategyHost&, bool) = 0;
    virtual bool stream_push_calculation(NativeStrategyHost&, double, std::int64_t) = 0;
};
} // inline namespace engine_script_run_v23

// One run. The request journal owns the public handles. Machine keys are
// their incarnations, not the (possibly empty or repeated) display labels.
class NativeOrderLink final : private order_machine::Money {
public:
    using Ticket = order_machine::Ticket;
    using Steps = order_machine::Steps;
    using Fill = order_machine::Fill;
    using Price = order_machine::Price;
    using Quote = order_machine::Machine::Quote;
    using Due = order_machine::Due;
    using Allowed = order_machine::Allowed;
    using Notice = native_order::MarginCallEvent;
    using Request = native_order::Request;
    using Live = native_order::LiveRequest;

    // The kernel's one admission before a trade: the request's incarnation,
    // the fill's price, whether the fill sells, opens and closes. True admits
    // the fill.
    using Admission = std::function<bool(Ticket, double price, bool sells, bool opens, bool closes)>;
    // That admission for one fill of a machine order, asked with the request
    // the order's key names (its incarnation in decimal). A key that names no
    // request is not asked about and admits; nothing here throws on a key.
    static bool admitted(const Admission&, const order_machine::Order&, double price,
                         Steps opening, Steps closing);

    // Borrow the current journal only for the duration of a query. A
    // standalone link may provide admission alone, without a journal.
    struct RequestAccess {
        Admission admit;
        const native_order::WorkingRequestCore* journal = nullptr;
    };
    using Access = std::function<RequestAccess()>;
    NativeOrderLink(const NativeRunSpec&, order_machine::RunGrid, Admission admission);
    NativeOrderLink(Access access, const NativeRunSpec&, order_machine::RunGrid);
    NativeOrderLink(const NativeOrderLink&) = delete;
    NativeOrderLink& operator=(const NativeOrderLink&) = delete;

    void set_order_cache_policy(const CacheDefaults& policy, const std::string& directory,
                                const ScratchIoPolicy& io) {
        machine_.set_order_cache_policy(policy, directory, io);
    }

    void rate(double fx);
    void seed(const std::vector<PyramidEntry>& lots, PositionSide side, double gains, double losses);
    double equity(double mark) const { return account_.equity(mark); }
    std::optional<double> liquidation_price() const;
    const order_action::SizeStep& book_unit() const noexcept { return machine_.quantity_step(); }
    double units(Steps count) const;
    // The requested quantity and the executable lots from the same budget.
    static std::pair<std::optional<double>, std::optional<double>> sized_quantities(
        const native_order::Sized&, double unit_price, double equity, const NativeRunSpec&);
    static std::optional<double> size(const native_order::Sized&, double unit_price,
                                      double equity, const NativeRunSpec&);
    const order_machine::State& state() const { return machine_.state(); }
    std::size_t exit_count() const { return machine_.exit_count(); }
    const order_machine::Account& account() const { return account_; }
    const order_machine::Account::State& balances() const { return account_.state(); }
    const Notice& decision() const { return issued_.id.empty() ? decision_ : issued_; }
    bool waiting() const;
    // A lot, or a working order that can open one. A close waiting for its
    // price is in the order list too, and covers nothing while flat.
    bool has_exit_target() const;
    void withdraw_call();
    void withdraw();

    // Price without moving a queue place. The call mark can precede the
    // first matching visit, for instance in the opening callback.
    static bool can_quote(const native_order::Trigger&);
    Quote quote(const Request&, double signed_units, double mark, Ticket previous = 0);
    Quote quote(const Request&, double signed_units, double mark, Ticket previous, Steps& before_funds);
    void measure_opening(native_order::Side, double mark, native_order::CommandContext&) const;
    // Only a command that can report withdrawals may end other group members.
    // Without a receiver, removing an order just retires its own prices and claims.
    using Withdrawn = std::function<void(Ticket)>;
    void place(const Live&, Ticket previous = 0, std::optional<Quote> quote = {},
               const Withdrawn& withdrawn = {});
    void cancel(Ticket incarnation, const order_machine::Group& continuing = {},
                const Withdrawn& withdrawn = {});
    // Report each peer with the index of its first standing target in book order.
    void cancel_requests(std::size_t count, const std::function<Ticket(std::size_t)>& at,
                         const std::function<void(std::size_t, Ticket)>& withdrawn = {});
    bool activate(Ticket incarnation, double price) {
        return machine_.activate(place_of(incarnation), price);
    }
    static bool needs_terms(const Live&);
    static bool place_at_arm(const Live&);
    order_machine::OrderSize book_size(double units) const noexcept;
    bool bookable(const Live&) const noexcept;
    static bool after_arm_print(const Request&);
    double working_units(Ticket incarnation) const;
    // The journal booked a group's cut. The close counts from it from now on.
    void keep_cut(const native_order::LiveRequest& live);
    void sync_cohort(const Live&, std::optional<native_order::Side>);
    // A position has opened. A close that waited for it takes its side.
    void take_side(const Live&);
    using MarketTickets = order_machine::storage::Index<std::uint64_t>;
    MarketTickets market_tickets() const;

    struct Slice {
        Ticket incarnation;
        Steps steps;
    };
    struct Delivery {
        Ticket incarnation = 0;
        double at = 0;
        Fill fill;
        std::optional<Notice> call;
        order_machine::storage::Slice<Slice> taken;

        void restore_notice(std::int64_t time, double units, double equity, double required);
    };
    struct Activation {
        Ticket incarnation;
        double at;
        Price::Kind kind;
        order_machine::Side side;
    };
    using Cuts = order_machine::storage::Slice<order_machine::Taken>;
    struct Take : std::function<Fill(Steps, double, const order_machine::Machine::Preferred&,
                                     std::optional<double>, const Cuts&)> {
        std::function<bool(Steps, double, std::optional<double>)> can_fill;
    };
    using GroupRecipient = std::function<bool(Ticket, Ticket)>;
    using Eligible = std::function<bool(Ticket)>;
    using Activations = order_machine::storage::Rows<Activation>;
    void at_print(double price, Ticket previous, const std::function<void()>& issue,
                  const std::function<void(Activations&, std::size_t)>& notify);
    // The receiver consumes the activations it can deliver on this turn.
    using Receive = std::function<void(Activations&, const Delivery*, const Take&,
                                       const order_machine::Machine::Preferred&, std::size_t)>;
    void visit(const NativeDriverPoint& point, bool at_print, const Receive&, const GroupRecipient&,
               const std::function<bool()>& between, const Eligible& eligible = {},
               const std::optional<MarketTickets>& tickets = {});
    void start(double price);
    void reply(double price, const Receive&, const GroupRecipient&, const std::optional<MarketTickets>&,
               const Eligible& = {});
    void release_workspace() noexcept {
        activations_ = Activations(nullptr);
        openings_ = order_machine::storage::Index<Ticket>(nullptr);
        machine_.release_workspace();
    }
    void look_at(double price);
    bool inside_band(double price);
    bool quiet_values(const order_machine::Machine::Prints& prices, double fx,
                      order_machine::Account::Values& values);
    void pass_print(double price);
    void keep_look(const order_machine::Account::Value& value) { account_.keep_margin(value); }
    void margin_call(double price, const Receive&);
    // A synchronous execution or a request whose size is supplied at its
    // crossing. The execution terms have already priced this point.
    execution::Status allocation(Delivery&, const Live&, const native_order::ExecutionPlan&,
                                 const std::vector<Ticket>& selected,
                                 const std::vector<PyramidEntry>& lots, double step, double tolerance) const;
    Delivery allocation(const Delivery& quote, const order_machine::Machine::Preferred&) const;
    Delivery cover_allocation(const Live&) const;
    std::vector<native_order::RequestHandle> sleeping_openings(const Live&) const;
    void refused_market(const Fill&);
    Delivery delivery(Fill fill, double at);
    void bind_opening(Ticket lot, Ticket incarnation) { openings_.set(lot, incarnation); }
    Delivery settle(const Take&, const Live&, const Fill& quote, double price,
                    const std::vector<Ticket>& selected);
    Delivery execute(const Live&, const Fill& quote, double price, const std::vector<Ticket>& selected);
    // Whether settle(), or without a turn execute(), would trade this quote.
    // Asking changes nothing.
    bool can_fill(const Take&, const Live&, const Fill& quote, double price);

private:
    friend class ::pineforge::NativeExecutionConsumer;
    // Borrow the run's ledger while the driver is delivering prices. A
    // booking can note a breach, but only a look can publish it.
    struct RiskRound {
        NativeExecutionConsumer& owner;
        // The current price and a breach noted on the way share one slot.
        std::variant<native_order::MatchCursor, native_order::NativeRiskEvent> note;
        explicit RiskRound(NativeExecutionConsumer&) noexcept;
        ~RiskRound();
        void point(const NativeCoordinate&);
        void settled(const native_order::ExecutionAppliedEvent&);
        RiskRound(const RiskRound&) = delete;
        RiskRound& operator=(const RiskRound&) = delete;
    };
    RiskRound* risk_ = nullptr;
    void start_day(std::int64_t day, const NativeCoordinate&);
    void look_at(double price, const NativeCoordinate&);
    Steps steps(double magnitude) const;
    std::optional<double> ceiling(const Live&, Steps opening, Steps closing) const;
    order_machine::Order current_order(const Live&, const Fill& quote) const;
    Ticket place_of(Ticket incarnation) const;
    static Price trigger(const native_order::Trigger&);
    static order_machine::Instruction instruction(const Live&);
    void discard_activation(Ticket previous);
    void displace(Ticket incarnation, const order_machine::Cover* successor,
                  const order_machine::Group& continuing, const Withdrawn&);
    void protect(const Live&, order_machine::Instruction, Ticket previous, const Withdrawn&);
    void cancellation_targets(Ticket incarnation, order_machine::storage::Index<>&);
    void reserve(order_machine::Cover);
    bool shared_book_price(const Live&) const;
    bool sleeping_price(const Live&) const;
    Price working_price(const Request&, order_machine::Side) const;
    std::optional<order_machine::Order> without_side(const order_machine::Order&, Steps before) const;
    void sleep_prices(const order_machine::storage::Index<>&);
    auto receiver(Activations&, const Receive&, std::optional<double> at, const GroupRecipient&);
    order_machine::Machine::TieRank market_rank(const std::optional<MarketTickets>&) const;
    void finish_visit(Activations&, const Receive&);
    auto preference(const Live&, const std::vector<Ticket>&) const;
    void map_cuts(Delivery&) const;
    Allowed asked(const order_machine::Asked&) override;
    double limit_distance(const order_machine::Instruction&, double distance) const override;
    bool admits(const order_machine::Order&, double price, Steps opening, Steps closing) override;
    std::optional<double> trail_seed(const order_machine::Instruction&) const override;
    Due booked(const order_machine::Booked&, Steps) override;
    Due look(double price, Steps waiting) override;
    std::string margin_call_id(Ticket number) const override;
    // The Flatten of a risk limit takes what is held at its turn.
    bool recounts_close() const override { return true; }
    void activated(const order_machine::Instruction&, Ticket, order_machine::Trigger,
                   double at, order_machine::Side, Steps, Ticket) override;
    void remember(double price, double equity);
    // A new shortage can be found while the preceding call is trading.
    mutable Notice issued_;

    class Desk final : public order_machine::Machine {
    public:
        using Machine::Machine;
        order_machine::Instruction working_terms(const order_machine::Exit&,
                                                 const order_machine::Working&) const override;
        using Machine::release_workspace;
        using Machine::allocation;
        using Machine::amount;
        using Machine::activate;
        using Machine::set_calculation_price;
        using Machine::place_price;
        using Machine::sleep_prices;
        using Machine::retire_price;
        using Machine::return_price;
        using Machine::turn_price;
        using Machine::take_current;
        using Machine::can_take_current;
        using Machine::quote;
        using Machine::submit;
        using Machine::cancel_index;
        using Machine::remove_selected;
        using Machine::order_pool;
        using Machine::match_pool;
    };
    Access access_;
    order_machine::Market market_;
    order_machine::Terms terms_;
    order_machine::Account account_;
    Desk machine_;
    std::optional<std::size_t> max_lots_;
    std::optional<double> max_abs_units_;
    // The cap in the book's present counts. A cap beyond every count never binds.
    std::optional<Steps> max_units() const noexcept {
        if (!max_abs_units_) return {};
        // A whole count can round just below its printed units.
        // Only a cap between counts needs cutting down.
        if (const auto whole = order_action::grid_count(*max_abs_units_, book_unit())) return *whole;
        return book_size(*max_abs_units_).steps.value_or(std::numeric_limits<Steps>::max());
    }
    std::optional<double> call_mark_;
    order_machine::storage::Index<Ticket> openings_{machine_.order_pool()};
    double fx_;
    Notice decision_;
    Activations activations_{machine_.order_pool()};
};

} // namespace pineforge
