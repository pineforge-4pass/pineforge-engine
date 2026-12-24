#include "../src/native_execution_consumer.hpp"
#include "native_event_rows_fixture.hpp"
#include "order_link_replay.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
namespace om = order_machine;

void require(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(what);
}

struct Looks final : om::Money {
    om::Money* account = nullptr;
    int count = 0;
    int sent = 0;
    template<class Run>
    void install(Run& run) {
        // Install the counter while the book is empty. The same desk
        // and the same account still receive the calls and fills.
        account = &run;
        om::Machine empty(run.market, this, &run.risk, run.machine.price_steps());
        empty.restore(run.machine.state());
        static_cast<om::Machine&>(run.machine) = empty;
    }
    const om::Account* payer() const override { return account->payer(); }
    om::Due booked(const om::Booked& lot, om::Steps waiting) override {
        return account->booked(lot, waiting);
    }
    void activated(const om::Instruction& terms, om::Ticket place, om::Trigger trigger,
                   double at, om::Side side, om::Steps units, om::Ticket lot) override {
        account->activated(terms, place, trigger, at, side, units, lot);
    }
    void sees_zero(om::Ticket lot) override { account->sees_zero(lot); }
    void call_issued(om::Ticket number) override { account->call_issued(number); }
    om::Due look(double price, om::Steps waiting) override {
        ++count;
        auto due = account->look(price, waiting);
        sent += due.sent || due.close;
        return due;
    }
};

enum class Change { Once, Repeat, Move };
constexpr std::int64_t first_time = 1736121600000LL;
constexpr std::int64_t minute = 60000, day = 1440 * minute;
constexpr int inside = 1000;
constexpr double absent = std::numeric_limits<double>::quiet_NaN();

class Held final : public source::PineStrategyHost {
public:
    Held(Change change, bool quick, std::int64_t step) : change_(change) {
        attach_pine_execution_adapter();
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.01);
        source::PineStrategyConfig config;
        config.initial_capital = 10000;
        configure_pine_strategy(config);
        if (step == day) set_pine_risk_max_intraday_loss(200, false);
        NativeExecutionConsumer::bound(*this).set_quiet_point_match(quick);
    }
    void on_source_bar(const Bar&) override {
        auto& run = source::OrderLinkTest::active(link_);
        const int i = pine_bar_index();
        if (!i) {
            looks.install(run);
            strategy_entry("held", true, absent, absent, 1);
            return;
        }
        require(run.machine.lots().size() == 1, "expected the held lot");
        if (i == 1 || change_ != Change::Once)
            strategy_exit("pair", "held", 160, 50 + (change_ == Change::Move ? i * 0.01 : 0));
        const auto& exits = run.machine.lots().front().exits;
        require(exits.size() == 1 && exits.front().work.size() == 2, "expected both prices");
        if (i > 1) counts.push_back(looks.count);
        looks.count = 0;
    }
    Looks looks;
    std::vector<int> counts;
private:
    Change change_;
};

// The first bar of a day is as quiet as any other: its opening sets what the
// day's loss is measured from, and three points are far from 200.
void count_looks(Change change, std::int64_t step) {
    std::vector<Bar> bars;
    for (int i = 0; i < inside + 2; ++i)
        bars.push_back({100, 103, 98, 101, 1, first_time + i * step});
    for (bool quick : {false, true}) {
        Held host(change, quick, step);
        host.run(bars.data(), static_cast<int>(bars.size()));
        if (host.counts.size() != inside || !host.last_error().empty()) {
            std::fprintf(stderr, "NOT COMPARED: calculations %zu/%d, error [%s]\n",
                         host.counts.size(), inside, host.last_error().c_str());
            throw std::runtime_error("missing calculations");
        }
        int quiet = 0;
        for (int count : host.counts) quiet += count == 1;
        std::printf("calls %d, days %d, band %d: %d quiet bars, first count %d\n",
                    static_cast<int>(change), step == day, quick, quiet, host.counts.front());
        for (int count : host.counts)
            require(count == (quick ? 1 : 5), "unexpected number of account looks");
    }
}

using Words = std::vector<std::uint64_t>;
void numbers(Words& words, std::initializer_list<double> values) {
    for (double value : values) {
        std::uint64_t bits;
        std::memcpy(&bits, &value, sizeof bits);
        words.push_back(bits);
    }
}

void record_book(Words& row, std::vector<std::string>& names,
                 const pineforge::detail::LotBook& lots, const TradeLedger& trades) {
    row.push_back(lots.size());
    for (const auto& lot : lots) {
        row.push_back(lot.entry_incarnation);
        row.push_back(lot.time);
        row.push_back(lot.entry_bar_index);
        row.push_back(lot.skip_entry_bar_high);
        row.push_back(lot.skip_entry_bar_low);
        row.push_back(lot.closes_before_entry);
        numbers(row, {lot.price, lot.qty, lot.max_runup, lot.max_drawdown,
                      lot.sampled_max_runup_pct, lot.sampled_max_drawdown_pct,
                      lot.entry_commission_account, lot.entry_commission_paid, lot.entry_commission_count});
        names.insert(names.end(), {lot.entry_id, lot.entry_comment});
    }
    row.push_back(trades.size());
    for (const auto& trade : trades) {
        row.push_back(trade.entry_time);
        row.push_back(trade.exit_time);
        row.push_back(trade.entry_incarnation);
        row.push_back(trade.is_long);
        row.push_back(trade.entry_bar_index);
        row.push_back(trade.exit_bar_index);
        row.push_back(trade.exit_from_bracket);
        row.push_back(trade.open_at_end);
        row.push_back(trade.closes_before_entry);
        row.push_back(static_cast<unsigned>(trade.close_cause));
        row.push_back(static_cast<unsigned>(trade.exit_intent));
        numbers(row, {trade.entry_price, trade.exit_price, trade.qty, trade.commission,
                      trade.pnl, trade.pnl_pct, trade.max_runup, trade.max_drawdown,
                      trade.entry_commission, trade.exit_commission, trade.cumulative_pnl,
                      trade.sampled_max_runup_pct, trade.sampled_max_drawdown_pct});
        names.insert(names.end(), {trade.entry_id, trade.exit_id, trade.entry_comment,
                                   trade.exit_comment});
    }
}

// The recorded row is after settlement, including the last orders of
// the calculation. Compare price and money bits, including signed zero.
class Series final : public source::PineStrategyHost {
public:
    Series(unsigned variant, bool buy, double margin, bool quick, std::int64_t step)
        : variant_(variant), buy_(buy) {
        attach_pine_execution_adapter();
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.25);
        source::PineStrategyConfig config;
        config.initial_capital = 1000;
        config.margin_long = config.margin_short = margin;
        config.pyramiding = 5;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = 0.125;
        config.process_orders_on_close = variant == 2;
        config.calc_on_order_fills = after_fills();
        config.close_entries_rule_any = variant == 3;
        configure_pine_strategy(config);
        if (variant == 4) set_pine_risk_max_intraday_loss(8, false);
        if (variant == 5) set_pine_risk_max_drawdown(5, false);
        if (variant == 6) set_pine_risk_max_intraday_filled_orders(3);
        if (variant == 7) {
            const std::int64_t times[]{first_time, first_time + 10 * step, first_time + 16 * step};
            const double rates[]{1, 2, 0.5};
            set_account_currency_fx_series(times, rates, 3);
        }
        if (variant == 10) set_pine_risk_max_cons_loss_days(2);
        fixture_retain_all_events();
        set_broker_state_hash_recording(true);
        NativeExecutionConsumer::bound(*this).set_quiet_point_match(quick);
    }

    std::uint64_t broker_state_hash_projection() const override {
        const auto hash = source::PineStrategyHost::broker_state_hash_projection();
        const auto& run = source::OrderLinkTest::active(link_);
        const auto& account = run.account.state();
        const auto events = event_rows::record(native_events(0));
        Words row{hash, native_continuation_hash(), events.rows, events.digest,
                  run.machine.state().tick, account.lots.size(), equity_curve_.size()};
        const auto e = equity_extremes();
        numbers(row, {min_equity_, max_equity_, e.runup, e.drawdown, e.runup_pct, e.drawdown_pct,
                      run.machine.state().here, account.last, account.gain, account.loss, run.rate,
                      run.risk.day_equity().value_or(absent)});
        for (const auto& lot : account.lots) {
            row.push_back(lot.number);
            row.push_back(static_cast<std::uint64_t>(lot.steps));
            numbers(row, {lot.price, lot.best, lot.worst, lot.run_up_percent, lot.drawdown_percent,
                          lot.fee.amount, lot.fee.count});
        }
        record_book(row, names, pyramid_entries_, trades_);
        for (const auto& point : equity_curve_) {
            row.push_back(point.time_ms);
            numbers(row, {point.equity, point.open_profit});
        }
        frames.push_back(std::move(row));
        return hash;
    }

    // An entry waits at a stop on either side, and each has an exit of its own. Variant 11 sends
    // them once in 24 bars. The other two send the exits at every calculation, and the entries as
    // long as nothing is held.
    void either_side(int i) {
        const int step = i % 24;
        if (step == 22) {
            strategy_cancel_all();
            strategy_close_all();
        }
        if (step > 21 || (variant_ == 11 && step)) return;
        const bool flat = source::OrderLinkTest::active(link_).machine.lots().empty();
        for (const bool up : {buy_, !buy_}) {
            const double d = up ? 1 : -1;
            const std::string id = up ? "up" : "down";
            if (flat) strategy_entry(id, up, absent, 100 + 6 * d, 1);
            strategy_exit("from " + id, id, 100 + 14 * d, 100 - 7 * d);
        }
    }

    void on_source_bar(const Bar& bar) override {
        const int i = pine_bar_index();
        const bool again = last_ == i;
        if (!again) {
            last_ = i;
            if (!i) looks.install(source::OrderLinkTest::active(link_));
            if (i && !after_fills() && looks.count == (variant_ == 2 ? 2 : 1)) ++quiet;
            looks.count = 0;
        }
        if (variant_ > 10) return either_side(i);
        if (again) return;
        const double d = buy_ ? 1 : -1;
        switch (i % 24) {
        case 0:
            strategy_entry("one", buy_, absent, absent, variant_ == 8 ? 6 : 2);
            break;
        case 1:
            if (variant_ != 8 && variant_ != 9)
                strategy_exit("pair", "one", 100 + 8 * d, 100 - 8 * d);
            break;
        case 4:
            strategy_entry("add", buy_, absent, absent, 1);
            break;
        case 5:
            strategy_order("bid", true, 1, 98, absent, "pair", 1);
            strategy_order("offer", false, 1, 102, absent, "pair", 1);
            break;
        case 6:
            strategy_order("stop", !buy_, 1, absent, bar.close - 2 * d);
            strategy_order("both", buy_, 1, bar.close - d, bar.close + d);
            break;
        case 9:
            strategy_cancel_all();
            strategy_entry("turn", !buy_, absent, absent, 2);
            break;
        case 10:
            strategy_exit("ride", "turn", absent, absent, absent, 6, bar.close - d);
            break;
        case 13:
            strategy_cancel_all();
            strategy_entry("again", buy_, absent, absent, 2);
            break;
        case 14:
            strategy_exit("zero", "again", absent, absent, absent, 12, 0);
            break;
        case 17:
            strategy_cancel_all();
            strategy_entry("last", !buy_, absent, absent, 1);
            break;
        case 18:
            strategy_exit("small", "last", absent, absent, 1, 0.5);
            break;
        case 22:
            strategy_cancel_all();
            strategy_close_all();
            break;
        }
    }

    const auto& hashes() const { return broker_state_hashes_; }
    mutable std::vector<Words> frames;
    mutable std::vector<std::string> names;
    int quiet = 0;
private:
    bool after_fills() const { return variant_ == 3 || variant_ == 13; }
    Looks looks;
    unsigned variant_;
    bool buy_;
    int last_ = -1;
};

std::vector<Bar> path(unsigned seed, unsigned variant, std::int64_t step) {
    std::mt19937 random(seed);
    std::vector<Bar> bars;
    for (int i = 0; i < 48; ++i) {
        const double open = 98 + (random() % 17) * 0.25;
        const double high = open + (random() % 16) * 0.25;
        const double low = open - (random() % 16) * 0.25;
        const double last = random() % 2 ? high : low;
        const auto time = first_time + i * step;
        Bar bar{open, high, low, last, 1, time};
        switch (i % 24) {
        case 0: case 1: case 2:
            bar = {100, 100, 100, 100, 1, time};
            break;
        case 3:
            if (variant == 8) bar = {100, 160, 99, 155, 1, time};
            else if (variant == 9) bar = {-1, -0.25, -6, -2, 1, time};
            else if (i == 3) bar = {100, 101, std::nextafter(92., 100.), 96, 1, time};
            else bar = {100, 108, 98, 108, 1, time};
            break;
        case 11:
            bar = {100, 106, 94, 100, 1, time};
            break;
        case 15:
            bar = {100, std::nextafter(100., 101.), 99.75, 100, 1, time};
            break;
        }
        bars.push_back(bar);
    }
    return bars;
}

void compare_bars(std::int64_t step) {
    int quiet = 0;
    for (unsigned variant = 0; variant < 14; ++variant) {
        for (double margin : {50., 100., 150.}) {
            for (bool buy : {false, true}) {
                const auto seed = 12773U + 1000 * variant + static_cast<unsigned>(margin) + buy;
                const auto bars = path(seed, variant, step);
                Series quick(variant, buy, margin, true, step), full(variant, buy, margin, false, step);
                for (auto* host : {&quick, &full}) {
                    const int n = static_cast<int>(bars.size());
                    if (variant == 1)
                        host->run(bars.data(), n, "", "", true, 4, MagnifierDistribution::ENDPOINTS);
                    else host->run(bars.data(), n);
                }
                if (!quick.last_error().empty() || !full.last_error().empty()
                    || quick.hashes().size() != bars.size() || full.hashes().size() != bars.size()
                    || quick.frames.size() < bars.size() || quick.frames.size() != full.frames.size()) {
                    std::fprintf(stderr, "NOT COMPARED seed %u: expected %zu bars; rows %zu/%zu, "
                                 "frames %zu/%zu, errors [%s]/[%s]\n", seed, bars.size(),
                                 quick.hashes().size(), full.hashes().size(), quick.frames.size(),
                                 full.frames.size(), quick.last_error().c_str(), full.last_error().c_str());
                    throw std::runtime_error("incomplete comparison");
                }
                for (std::size_t i = 0; i < quick.frames.size(); ++i) {
                    if (quick.frames[i] == full.frames[i]) continue;
                    std::fprintf(stderr, "FAIL seed %u at recorded row %zu\n", seed, i);
                    throw std::runtime_error("bar values diverged");
                }
                require(quick.hashes() == full.hashes() && quick.names == full.names,
                        "broker rows or trade labels diverged");
                require(quick.native_continuation_hash() == full.native_continuation_hash(),
                        "final continuation diverged");
                require(full.quiet == 0, "the walk missed a look");
                // Of the 47 bars behind the first one four trade: 3 and 11, and each 24 later. An
                // entry gets its units at its call, and then nothing was held. So the second one
                // closes the lot of the first and opens none. No other bar comes to a level.
                if ((variant == 11 || variant == 12) && quick.quiet != 43) {
                    std::fprintf(stderr, "variant %u: %d quiet bars, 43 expected\n", variant, quick.quiet);
                    throw std::runtime_error("an exit for an entry that waits had a bar walked");
                }
                quiet += quick.quiet;
            }
        }
    }
    std::printf("seeded paths, days %d: %d quiet bars\n", step == day, quiet);
    require(quiet > 0, "no quiet bar on the seeded paths");
}

enum class Edge { Pair, Start, Best };

class Edges final : public source::PineStrategyHost {
public:
    Edges(Edge edge, bool upper, double below, double above)
        : edge_(edge), upper_(upper), below_(below), above_(above) {
        attach_pine_execution_adapter();
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.25);
        source::PineStrategyConfig config;
        config.initial_capital = 10000;
        configure_pine_strategy(config);
        set_pine_risk_max_intraday_loss(200, false);
    }

    void on_source_bar(const Bar&) override {
        auto& run = source::OrderLinkTest::active(link_);
        auto& machine = run.machine;
        const int i = pine_bar_index();
        if (!i) {
            looks.install(run);
            strategy_entry("lot", true, absent, absent, 1);
        } else if (i == 1) {
            if (edge_ == Edge::Pair) strategy_exit("prices", "lot", above_, below_);
            if (edge_ == Edge::Start)
                strategy_exit("prices", "lot", absent, below_, absent, 80, above_);
            if (edge_ == Edge::Best)
                strategy_exit("prices", "lot", absent, absent, absent, (100 - below_) * 4, 0);
            require(!machine.next(100, below_ + 0.25), "lower interior crossing");
            require(!machine.next(100, top()), "upper interior crossing");
            require(machine.next(100, below_) == below_, "missing lower edge");
            if (edge_ != Edge::Best)
                require(machine.next(100, above_) == above_, "missing upper edge");
            best_ = trail();
            looks.count = 0;
        } else if (i == 2) {
            require(looks.count == 1 && !looks.sent, "interior needed a look or sent an order");
            require(trail() == best_, "interior moved a trail");
            looks.count = 0;
        } else if (i == 3) {
            require(looks.count >= 5, "an edge missed its walk");
            if (!upper_ || edge_ == Edge::Pair) require(machine.lots().empty(), "edge missed fill");
            else require(trail() == above_ && trail() != best_, "edge missed trail move");
            reached = true;
        }
    }

    double top() const { return edge_ == Edge::Best ? 100 : above_ - 0.25; }
    bool reached = false;
private:
    std::optional<double> trail() const {
        const auto& lots = source::OrderLinkTest::active(link_).machine.lots();
        require(lots.size() == 1 && lots.front().exits.size() == 1, "missing exit");
        return lots.front().exits.front().trail.best;
    }
    Looks looks;
    Edge edge_;
    bool upper_;
    double below_, above_;
    std::optional<double> best_;
};

void check_edges() {
    std::mt19937 random(19313);
    for (Edge edge : {Edge::Pair, Edge::Start, Edge::Best}) {
        for (int n = 0; n < 8; ++n) {
            const double low = 99 - (random() % 32) * 0.25;
            const double high = edge == Edge::Best ? std::nextafter(100., 101.)
                                                   : 101 + (random() % 32) * 0.25;
            for (bool upper : {false, true}) {
                Edges host(edge, upper, low, high);
                const Bar bars[]{{100, 100, 100, 100, 1, first_time},
                                 {100, 100, 100, 100, 1, first_time + 60000},
                                 {100, host.top(), low + 0.25, 100, 1, first_time + 120000},
                                 {100, upper ? high : 100, upper ? 100 : low, 100, 1, first_time + 180000}};
                host.run(bars, 4);
                require(host.reached && host.last_error().empty(), "incomplete edge path");
            }
        }
    }
}

class Resting final : public NativeStrategyHost {
public:
    void send(const native_order::Request& request) {
        require(submit(request).status == native_order::SubmitStatus::Accepted, "order refused");
    }
    void on_native_run_begin() override {
        send({native_order::Transact{2}, "held", ""});
        send({native_order::Transact{1}, "bid", "", native_order::Limit{70}});
        send({native_order::Transact{-1}, "offer", "", native_order::Limit{130}});
    }
    void on_native_bar_open(const Bar&, const NativeDecisionContext&) override {
        if (++opens == 5) send({native_order::Transact{-1}, "cut", ""});
    }
    void on_native_sub_bar(const Bar&, const NativeDecisionContext&) override {
        sub.push_back(native_continuation_hash());
    }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        const auto events = event_rows::record(native_events(0));
        Words row{native_continuation_hash(), events.rows, events.digest};
        const auto e = equity_extremes();
        numbers(row, {min_equity_, max_equity_, e.runup, e.drawdown, e.runup_pct, e.drawdown_pct});
        record_book(row, names, pyramid_entries_, trades_);
        frames.push_back(std::move(row));
    }
    Words curve() const {
        Words words;
        for (const auto& point : equity_curve_) {
            words.push_back(point.time_ms);
            numbers(words, {point.equity, point.open_profit});
        }
        return words;
    }
    int opens = 0;
    Words sub;
    std::vector<std::string> names;
    std::vector<Words> frames;
};

void native_bars() {
    for (bool smaller : {false, true}) {
        NativeRunSpec spec;
        spec.identity = {"resting", 1};
        spec.input_tf = spec.script_tf = "5";
        spec.tickerid = "TEST:HELD";
        spec.timezone = "UTC";
        spec.session = "24x7";
        spec.slot_label_policy = NativeSlotLabelPolicy::Canonical;
        spec.initial_capital = 10000;
        spec.point_value = spec.account_fx = 1;
        spec.price_tick = 0.25;
        spec.price_grid = NativePriceGrid::QuantizeFillsAndTriggers;
        spec.event_retention = NativeEventRetention::Full;
        spec.report_policy = NativeReportPolicy::KernelRecorded;
        std::vector<Bar> bars;
        IntrabarPath::lower_tf pieces;
        pieces.tf = "1";
        pieces.samples = 4;
        std::mt19937 random(25409);
        for (int i = 0; i < 12; ++i) {
            const auto time = first_time + 300000 * i;
            const double high = !smaller && i == 7 ? 130 : 105;
            bars.push_back({100, high, 95, 101, 5, time});
            for (int j = 0; j < 5; ++j) {
                const double top = i == 7 && j == 2 ? 130 : 102 + (random() % 8) * 0.25;
                pieces.bars.push_back({100, top, 98, j == 4 ? 101. : 100., 1, time + 60000 * j});
            }
        }
        if (smaller) spec.intrabar.value = pieces;
        Resting quick, full;
        for (auto* host : {&quick, &full}) {
            NativeExecutionConsumer::bound(*host).set_quiet_point_match(host == &quick);
            require(host->configure_native(spec).status == NativeSetupStatus::Applied, "setup failed");
            host->run(bars.data(), static_cast<int>(bars.size()));
        }
        const auto quiet = NativeExecutionConsumer::bound(quick).quiet_points();
        std::printf("resting orders, smaller %d: %llu quiet prints\n",
                    smaller, static_cast<unsigned long long>(quiet));
        if (quick.frames.size() != bars.size() || full.frames.size() != bars.size()
            || (smaller && (quick.sub.size() != pieces.bars.size() || full.sub.size() != pieces.bars.size()))
            || quick.native_state().kind != NativeLifecycleKind::Completed
            || full.native_state().kind != NativeLifecycleKind::Completed) {
            std::fprintf(stderr, "NOT COMPARED: bars %zu/%zu of %zu, pieces %zu/%zu of %zu, "
                         "errors [%s]/[%s]\n", quick.frames.size(), full.frames.size(), bars.size(),
                         quick.sub.size(), full.sub.size(), smaller ? pieces.bars.size() : 0,
                         quick.last_error().c_str(), full.last_error().c_str());
            throw std::runtime_error("missing native rows");
        }
        require(quiet >= 4 && NativeExecutionConsumer::bound(full).quiet_points() == 0,
                "resting orders did not take the band");
        require(quick.sub == full.sub && quick.frames == full.frames && quick.names == full.names,
                "native steps diverged");
        require(!quick.curve().empty() && quick.curve() == full.curve(), "native curve diverged");
        require(quick.native_continuation_hash() == full.native_continuation_hash()
                && quick.broker_state_hash() == full.broker_state_hash(), "native hashes diverged");
        require(quick.trade_count() >= 2, "opening call or reached offer missing");
    }
}

// A script trades at the close. As that fill is told, its host sends an order of its own, which waits
// far away, so every bar behind it is quiet. Each calculation reads the digest of the bar before it.
class Beside final : public source::PineStrategyHost {
public:
    explicit Beside(bool quick) {
        attach_pine_execution_adapter();
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.01);
        source::PineStrategyConfig config;
        config.initial_capital = 10000;
        config.process_orders_on_close = true;
        configure_pine_strategy(config);
        NativeExecutionConsumer::bound(*this).set_quiet_point_match(quick);
    }
    void on_source_bar(const Bar&) override {
        digests.push_back(broker_state_hash());
        if (!pine_bar_index()) strategy_entry("held", true, absent, absent, 1);
    }
    void on_native_applied_event(const native_order::ExecutionAppliedEvent&, const NativeDecisionContext&) override {
        native_order::Request own{native_order::Transact{1}, "own", ""};
        own.trigger = native_order::Limit{50};
        sent += submit(own).handle.has_value();
    }
    std::vector<std::uint64_t> digests;
    int sent = 0;
};

void order_behind_the_close() {
    std::vector<Bar> bars;
    for (int i = 0; i < 6; ++i) bars.push_back({100, 103, 98, 101, 1, first_time + i * minute});
    Beside quick(true), full(false);
    for (auto* host : {&quick, &full}) {
        host->run(bars.data(), static_cast<int>(bars.size()));
        require(host->last_error().empty() && host->sent == 1 && host->digests.size() == bars.size(),
                "the host has sent no order behind the close");
    }
    require(quick.digests == full.digests, "digests behind a host's own order diverged");
}
} // namespace

int main() try {
    count_looks(Change::Once, minute);
    count_looks(Change::Repeat, minute);
    count_looks(Change::Move, minute);
    count_looks(Change::Once, day);
    compare_bars(minute);
    compare_bars(day);
    native_bars();
    order_behind_the_close();
    check_edges();
    return 0;
} catch (const std::exception& error) {
    std::fprintf(stderr, "FAIL test_quiet_band: %s\n", error.what());
    return 1;
}
