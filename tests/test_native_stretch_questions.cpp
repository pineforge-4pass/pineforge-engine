// A program may ask its engine for anything at any bar, however long it was silent before.
// Each program here runs as it is and in a run whose bars all go the ordinary way, and where
// its questions come at every bar, at every third or seldom, once more asking for the run's
// state at every bar as well. They must read the same at every bar without a question, get the
// same answers and leave the same run behind.
//
// Red where a question doesn't first write down what the quiet bars before it left open, or what
// its own bar still owes behind an order. Red as well where the bars behind one don't go by
// together again, whether it asked or sent something, where a bar with orders alone doesn't go by
// with others itself, or where the rest of a bar on whose way something has traded doesn't.
//
// Source-free: this TU runs in the kernel-only profile.
#include "../src/native_execution_consumer.hpp"
#include "native_current_fixture.hpp"
#include <pineforge/order_action.hpp>
#include <pineforge/selected_window.h>

#include <cstdint>
#include <cstring>
#include <optional>
#include <random>
#include <string>
#include <tuple>
#include <vector>

namespace pineforge {
inline namespace engine_script_run_v23 {
struct NativeExecutionConsumerProbe {
    // Does the bar go by together with others? This is no question to the run.
    static bool goes_by(const NativeExecutionConsumer& run) {
        return run.watch_ == NativeExecutionConsumer::Watch::Owed;
    }
    // Or has it had an order in its call and nothing else?
    static bool still_goes_by(const NativeExecutionConsumer& run) {
        return goes_by(run) || run.watch_ == NativeExecutionConsumer::Watch::Rest;
    }
};
}  // inline namespace engine_script_run_v23
}  // namespace pineforge

namespace {
using namespace r4_test;

constexpr std::int64_t kMinute = 60000, kDay = 1440 * kMinute;

enum class Ask {
    State, Position, Marked, Lots, LotValues, Runup, RunupPercent, Drawdown, DrawdownPercent,
    Events, OrderEvents, Dropped, Continuation, Broker, Fills, Working, Point, Partial,
    Liquidation, Risk, Report, Receipt, Series,
    Submit, Replace, Cancel, Resend, Market, Execute, Acknowledge,
    Throw, Abort,
    Count
};
constexpr Ask kFirstOrder = Ask::Submit, kFirstEnd = Ask::Throw;
enum class Opening { Unheard, Looks, Asks }; // whether a program has a call there, and asks in it

// Every value as it stands in memory.
struct Words {
    std::vector<std::uint64_t> list;
    template<class T> void add(T value) {
        static_assert(std::is_arithmetic_v<T> || std::is_enum_v<T>);
        std::uint64_t word = 0;
        std::memcpy(&word, &value, sizeof value);
        list.push_back(word);
    }
    template<class... T> void operator()(T... values) { (add(values), ...); }
};

void write(Words& out, const Bar& bar) {
    out(bar.open, bar.high, bar.low, bar.close, bar.volume, bar.timestamp);
}
void write(Words& out, const native_calendar::NativeInterval& slot) {
    out(slot.open_ms, slot.eligible_open_ms, slot.last_traded_close_ms, slot.next_period_open_ms,
        slot.next_input_open_ms);
}
void write(Words& out, const NativeCoordinate& at) {
    out(at.ordinal, at.interval_index, at.input_interval_index, at.open_ms, at.eligible_open_ms,
        at.last_traded_close_ms, at.next_period_open_ms, at.next_input_open_ms,
        at.effective_time_ms, at.source_price_time_ms, at.provenance, at.path_phase,
        at.completion, at.distribution_point);
}
void write(Words& out, const NativeDecisionContext& context) {
    write(out, context.coordinate);
    write(out, context.input_interval);
    write(out, context.script_interval);
    const auto& counts = context.driver_statistics;
    out(context.decision_floor_ms, context.sub_index, context.sub_count,
        context.is_terminal_sub_bar, context.in_session, context.opens_session_day,
        context.closes_session_day, context.closes_session_day_open_ended,
        context.sub_bar_open_ms, context.script_bar_open_ms, counts.intrabar_path_enabled,
        counts.sub_bars_per_script_bar, counts.samples_per_sub_bar, counts.sub_bars_processed,
        counts.sample_ticks_processed);
}
void write_report(Words& out, const BacktestEngine& engine) {
    struct Held {
        ReportC c{};
        ~Held() { BacktestEngine::free_report(&c); }
    } held;
    engine.fill_report(&held.c);
    const auto& r = held.c;
    out(r.total_trades, r.trades_len, r.net_profit, r.input_bars_processed,
        r.script_bars_processed, r.equity_curve_len, r.broker_state_hash_len);
    std::vector<std::uint64_t> numbers((sizeof r.metrics + 7) / 8);
    std::memcpy(numbers.data(), &r.metrics, sizeof r.metrics);
    out.list.insert(out.list.end(), numbers.begin(), numbers.end());
    for (int i = 0; i < r.trades_len; ++i) {
        const auto& t = r.trades[i];
        out(t.entry_time, t.exit_time, t.entry_price, t.exit_price, t.pnl, t.pnl_pct, t.is_long,
            t.max_runup, t.max_drawdown, t.qty, t.commission, t.entry_bar_index,
            t.exit_bar_index, t.open_at_end, t.entry_commission);
    }
    for (std::int64_t i = 0; i < r.equity_curve_len; ++i)
        out(r.equity_curve[i].time_ms, r.equity_curve[i].equity, r.equity_curve[i].open_profit);
    // The texts of a trade are read one by one.
    for (int i = 0; i < engine.trade_count(); ++i) {
        const auto trade = engine.get_trade(i);
        for (const auto* text : {&trade.entry_id, &trade.entry_comment, &trade.exit_id, &trade.exit_comment}) {
            out(text->size());
            for (const char letter : *text) out(letter);
        }
    }
}

// Holds a position between a stop and a goal, and opens the next one when it is out.
// Whatever else it asks for comes at its `first` bar and at every `every`-th behind it.
struct Program : NativeStrategyHost {
    using Questions = std::vector<std::vector<Ask>>; // for one bar after the other
    Questions asks;
    int first = 0, every = 1;
    bool restless = false;
    double way = 1.0;    // it buys, or it sells
    double room = .4;    // to its stop and to its goal
    bool trails = false; // its stop follows the price
    int opens = 0;       // a selected window opens ahead of this bar, and nothing may trade before
    Opening opening = Opening::Unheard;

    struct Answer {
        int bar;
        int what;
        std::vector<std::uint64_t> words;
        bool operator==(const Answer& other) const {
            return bar == other.bar && what == other.what && words == other.words;
        }
    };
    std::vector<Answer> told;
    std::vector<std::vector<std::uint64_t>> seen;
    int bars = 0, together = 0;
    int traded = 0, kept = 0; // bars inside a day on whose way something traded, and those that went by behind it
    int still = 0;            // bars that go by together at the end of its call as well

    void on_native_run_begin() override {
        run_ = static_cast<const NativeExecutionConsumer*>(&execution_consumer());
        told.clear();
        seen.clear();
        bars = together = traded = kept = still = whole_ = 0;
        trades_ = false;
        wants_in_ = true;
        guarded_ = false;
        exits_.clear();
        far_.reset();
    }

    void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
        // The first bar of a day and its last one go the ordinary way. Of hours that is a twelfth.
        // So do the last input of a higher bar and the first one of the next.
        const bool whole = whole_ > 0;
        whole_ -= whole;
        if (std::exchange(trades_, false) && !whole && !context.opens_session_day
            && !context.closes_session_day) {
            ++traded;
            kept += NativeExecutionConsumerProbe::goes_by(*run_);
        }
        look(bar, context);
        const int at = bars++;
        if (at >= opens && std::exchange(wants_in_, false)) (void)submit({no::Transact{2 * way}, "in", ""});
        if (opening != Opening::Asks) ask_at(at, bar);
        still += NativeExecutionConsumerProbe::still_goes_by(*run_);
    }

    void look(const Bar& bar, const NativeDecisionContext& context) {
        together += NativeExecutionConsumerProbe::goes_by(*run_);
        Words now;
        write(now, bar);
        write(now, current_bar_);
        write(now, context);
        now(bar_index_, trade_count(), net_profit_sum_);
        seen.push_back(std::move(now.list));
        if (restless) (void)native_state();
    }

    void ask_at(int at, const Bar& bar) {
        if (at < first || (at - first) % every || asks.empty()) return;
        for (const Ask what : asks[static_cast<std::size_t>((at - first) / every) % asks.size()])
            ask(what, bar);
    }

    void on_native_timeframe_bar(const Bar& bar, const NativeTimeframeBarContext& context) override {
        Words out;
        write(out, bar);
        write(out, context.interval);
        out(context.subscription, context.completion, context.delivered_at_ms);
        told.push_back({bars, -2, std::move(out.list)});
        whole_ = 2;
    }

    void on_native_applied(const no::ExecutionAppliedEvent& event,
                           const NativeDecisionContext& context) override {
        Words out;
        out(event.ordinal, event.resolved_price, event.opened_units, event.closed_units);
        told.push_back({bars, -1, std::move(out.list)});
        // A trade in a calculation is none on the way.
        trades_ |= context.coordinate.path_phase != NativePathPhase::None;
        if (!physical_position().lot_count) {
            (void)cancel_all();
            guarded_ = false;
            exits_.clear();
            far_.reset();
            wants_in_ = true;
        } else if (!std::exchange(guarded_, true)) {
            no::Request stop{no::Flatten{}, "stop", "", no::Stop{event.resolved_price - way * room}};
            if (trails) stop.trigger = no::Trail{room};
            guard(stop);
            guard({no::Flatten{}, "goal", "", no::Limit{event.resolved_price + way * room}});
        }
    }

    void guard(const no::Request& exit) {
        const auto placed = submit(exit);
        if (placed.handle) exits_.push_back({exit, *placed.handle});
    }

    void ask(Ask what, const Bar& bar) {
        Words out;
        // An answer that is thrown is one too. The program's own ends the run.
        if (what == Ask::Throw) throw std::runtime_error("the program's own");
        try {
            answer(what, bar, out);
        } catch (const std::exception& e) {
            for (const char letter : std::string(e.what())) out(letter);
        }
        told.push_back({bars - 1, static_cast<int>(what), std::move(out.list)});
    }

    // Behind its end.
    std::vector<std::uint64_t> ending(const Bar& last) {
        Words out;
        const auto state = native_state();
        out(state.kind, state.completion, state.failure.code, state.failure.operation,
            state.failure.ordinal, last_run_status(), bars, bars_in_market_);
        for (const char letter : last_error()) out(letter);
        pf_selected_window_counts_v1 counts{};
        counts.struct_size = sizeof counts;
        counts.version = 1;
        out(NativeExecutionConsumer::selected_window_counts_v1(this, &counts), counts.fed_input_bars,
            counts.fed_script_bars, counts.preroll_input_bars, counts.preroll_script_bars,
            counts.window_input_bars, counts.window_script_bars);
        told.clear();
        for (int i = 0; i < static_cast<int>(kFirstOrder); ++i) ask(static_cast<Ask>(i), last);
        for (const auto& row : told) {
            out(row.what, row.words.size());
            out.list.insert(out.list.end(), row.words.begin(), row.words.end());
        }
        return std::move(out.list);
    }

private:
    void answer(Ask what, const Bar& bar, Words& out) {
        switch (what) {
        case Ask::State: {
            const auto state = native_state();
            out(state.kind, state.phase, state.consumed_high_water, state.decision_floor_ms,
                native_decision_floor());
            break;
        }
        case Ask::Position: {
            const auto book = physical_position();
            out(book.signed_units, book.average_price, book.lot_count);
            break;
        }
        case Ask::Marked: out(native_marked_equity(bar.close), current_equity()); break;
        case Ask::Lots:
            for (const auto& lot : native_open_lots(bar.close))
                out(lot.ordinal, lot.entry_incarnation, lot.entry_price, lot.signed_units,
                    lot.entry_commission, lot.unrealized_pnl, lot.favorable_excursion,
                    lot.adverse_excursion);
            break;
        case Ask::LotValues:
            (void)visit_native_open_lot_values(&out,
                [](void* to, std::uint64_t entry, double units, double value) {
                    (*static_cast<Words*>(to))(entry, units, value);
                    return true;
                });
            break;
        case Ask::Runup: out(open_trade_max_runup(0)); break;
        case Ask::RunupPercent: out(open_trade_max_runup_percent(0)); break;
        case Ask::Drawdown: out(open_trade_max_drawdown(0)); break;
        case Ask::DrawdownPercent: out(open_trade_max_drawdown_percent(0)); break;
        case Ask::Events:
            for (const auto& row : native_events(0)) {
                out(row.kind, row.ordinal);
                if (!row.driver) continue;
                write(out, row.driver->coordinate);
                out(row.driver->raw_price, row.driver->sequence.has_value(), row.driver->matching,
                    row.driver->excursion);
            }
            break;
        case Ask::OrderEvents:
            for (const auto& row : native_order_events(0)) out(row.kind, row.ordinal);
            break;
        case Ask::Dropped:
            out(native_events_dropped(NativeEventKind::Command),
                native_events_dropped(NativeEventKind::Driver),
                native_events_dropped(NativeEventKind::Account), native_event_window_start(),
                native_order_event_window_start());
            break;
        case Ask::Continuation: out(native_continuation_hash()); break;
        case Ask::Broker: out(broker_state_hash()); break;
        case Ask::Fills: out(native_order_fill_digest()); break;
        case Ask::Working:
            for (const auto& row : native_working_requests())
                out(row.definition->handle.incarnation, row.trigger_state.index());
            break;
        case Ask::Point:
            if (const auto point = current_execution_point()) {
                write(out, point->decision);
                out(point->price, point->quote_kind, point->quote_origin_ordinal);
            }
            break;
        case Ask::Partial:
            if (const auto part = current_partial_bar()) write(out, *part);
            break;
        case Ask::Liquidation: out(native_liquidation_price().value_or(-1.0)); break;
        case Ask::Risk: {
            const auto risk = native_risk_state();
            out(risk.blocked, risk.has_day, risk.day_ordinal, risk.fills_today,
                risk.consecutive_loss_days, risk.peak_equity, risk.day_open_equity);
            break;
        }
        case Ask::Report: write_report(out, *this); break;
        case Ask::Receipt: {
            metrics::MetricsExtentReceiptV1 receipt;
            const auto status = metrics_extent_receipt_v1(&receipt);
            const auto& stop = receipt.stop_boundary;
            out(status, receipt.route, stop.completed_marks, stop.input_index, stop.kind);
            break;
        }
        case Ask::Series:
            for (std::size_t i = 0; i < 3; ++i)
                if (const auto higher = native_series_bar(i)) write(out, *higher);
            break;
        case Ask::Submit: {
            const auto placed = submit({no::Transact{1}, "far", "", no::Limit{bar.close - .15}});
            if (placed.handle) far_ = placed.handle;
            out(placed.status, placed.event_ordinal);
            break;
        }
        case Ask::Replace:
            if (far_) {
                const auto moved = replace(*far_,
                    {no::Transact{1}, "near", "", no::Limit{bar.close - .05}});
                if (moved.successor) far_ = moved.successor;
                out(moved.status, moved.event_ordinal);
            }
            break;
        case Ask::Cancel:
            if (far_) {
                const auto gone = cancel(*far_);
                out(gone.status, gone.event_ordinal);
            }
            break;
        case Ask::Resend:
            for (auto& exit : exits_) {
                const auto again = replace(exit.handle, exit.request);
                if (again.successor) exit.handle = *again.successor;
                out(again.status, again.event_ordinal);
            }
            break;
        case Ask::Market: {
            const auto placed = submit_market({no::Transact{1}, "now", ""});
            out(placed.status, placed.event_ordinal);
            break;
        }
        case Ask::Execute: {
            const auto placed = submit({no::Transact{1}, "here", ""});
            if (!placed.handle) break;
            const auto done = execute_current({*placed.handle, NativeCurrentPriceRule::AsPresented});
            out(placed.event_ordinal, done.index());
            if (const auto* fill = std::get_if<no::ExecutionAppliedEvent>(&done))
                out(fill->ordinal, fill->resolved_price);
            break;
        }
        case Ask::Acknowledge: {
            const auto rows = native_order_events(0);
            native_acknowledge_order_events(rows.empty() ? 0 : rows.back().ordinal);
            native_acknowledge_events(rows.empty() ? 0 : rows.back().ordinal);
            break;
        }
        case Ask::Abort: request_abort(); break;
        case Ask::Throw:
        case Ask::Count: break;
        }
    }

    struct Exit {
        no::Request request;
        no::RequestHandle handle; // the one it has now
    };

    const NativeExecutionConsumer* run_ = nullptr;
    bool wants_in_ = true, guarded_ = false, trades_ = false;
    int whole_ = 0; // inputs from here on that a higher bar takes in with a step of its own
    std::vector<Exit> exits_;
    std::optional<no::RequestHandle> far_;
};

struct Opener : Program {
    void on_native_bar_open(const Bar& bar, const NativeDecisionContext& context) override {
        look(bar, context);
        if (opening == Opening::Asks) ask_at(bars, bar);
    }
};

// Prices in hundredths that wander.
std::vector<Bar> feed(int count, std::int64_t start, std::int64_t length,
                      const std::function<bool(std::int64_t)>& open) {
    std::mt19937 random(20241223);
    const auto up_to = [&](unsigned most) { return static_cast<int>(random() % (most + 1)); };
    std::vector<Bar> bars;
    int close = 10000;
    for (std::int64_t at = start; static_cast<int>(bars.size()) < count; at += length) {
        if (!open(at)) continue;
        const int from = close;
        close += up_to(12) - 6;
        const int high = std::max(from, close) + up_to(3);
        const int low = std::min(from, close) - up_to(3);
        bars.push_back({from / 100., high / 100., low / 100., close / 100., 1. + up_to(9), at});
    }
    return bars;
}

struct Case {
    const char* name;
    NativeRunSpec spec;
    const std::vector<Bar>* bars;
    bool stream = false;
    bool rests = true; // its quiet bars have to go by together
    double way = 1.0;
    bool trails = false;
    Opening opening = Opening::Unheard;
    const NativeFxCurve* rates = nullptr;
    bool summary = false; // no list in its report, only what the lists add up to
    bool folds = false;   // its metrics are folded bar by bar, and no curve is kept
    double room = .4;     // to the stop and to the goal
    int opens = 0;        // the bar ahead of which a selected window opens, if there is one
};

// A host that takes the metrics without the curve says so before each run.
void fold_metrics(Program& program, const NativeRunSpec& spec, const std::vector<Bar>& bars) {
    using metrics::MetricsStreamingStatusV1;
    MetricsPlainDeclarationV1 built_in;
    built_in.builtin_presenter = built_in.builtin_marks = built_in.builtin_scheduler = 1;
    MetricsPlainInputsV1 shape;
    shape.declaration = &built_in;
    shape.module_contract_bound = shape.historical_batch = shape.equal_resolved_timeframes = 1;
    shape.intrabar_none = shape.builtin_host_marks = shape.feed_tolerant_passthrough = 1;
    shape.final_admitted_view_bound = 1;
    metrics::MetricsExtentPlanV1 plan;
    plan.extent = {static_cast<std::int64_t>(bars.size()), bars.front().timestamp,
                   bars.back().timestamp, 0, 0};
    plan.attempt = plan.input_generation = plan.admitted_view = 1;
    plan.spec_identity = native_run_spec_digest(spec);
    plan.present = 1;
    metrics::MetricsStreamingConfigV1 wanted;
    wanted.metrics_needed = metrics::kMetricsNeedAllV1
        & ~(metrics::kMetricsNeedReturnsV1 | metrics::kMetricsNeedCurveV1);
    wanted.attempt = wanted.input_generation = wanted.admitted_view = 1;
    wanted.spec_identity = plan.spec_identity;
    wanted.deterministic_replay = 1;
    wanted.curve_available = 0;
    metrics::MetricsExtentReceiptV1 admitted;
    REQUIRE(program.admit_metrics_plain_v1(shape, plan, &admitted) == MetricsStreamingStatusV1::Ok);
    REQUIRE(program.prepare_metrics_streaming_v1(wanted, plan) == MetricsStreamingStatusV1::Ok);
}

void play(Program& program, const Case& run, int number) {
    auto spec = run.spec;
    spec.identity.run_number = static_cast<std::uint64_t>(number);
    REQUIRE(program.configure_native(spec).status == NativeSetupStatus::Applied);
    const auto& bars = *run.bars;
    const int count = static_cast<int>(bars.size());
    if (run.rates)
        REQUIRE(program.configure_native_fx_curve(*run.rates).status == NativeSetupStatus::Applied);
    if (run.summary) {
        REQUIRE(program.set_optional_report_mode(report_sequence::ReportMode::SummaryOnly) == 0);
        REQUIRE(program.set_equity_report_mode(ReportMode::SUMMARY_ONLY) == 0);
    }
    if (run.opens) {
        const pf_selected_window_config_v1 window{sizeof window, 1,
            bars[static_cast<std::size_t>(run.opens)].timestamp, bars.back().timestamp + kMinute};
        REQUIRE(NativeExecutionConsumer::set_selected_window_v1(&program, &window) == 0);
    }
    if (run.folds) {
        fold_metrics(program, spec, bars);
        program.run(bars.data(), count);
        if (program.native_state().kind != NativeLifecycleKind::Completed) return;
        // Only such a run notes where it stops.
        metrics::MetricsExtentReceiptV1 receipt;
        (void)program.metrics_extent_receipt_v1(&receipt);
        CHECK(receipt.stop_boundary.input_index == count - 1);
        CHECK(receipt.stop_boundary.completed_marks == count);
        return;
    }
    if (!run.stream) return program.run(bars.data(), count);
    REQUIRE(program.stream_begin(bars.data(), count / 2, spec.input_tf, spec.script_tf));
    for (int i = count / 2; i < count; ++i)
        if (!program.stream_push_bar(bars[static_cast<std::size_t>(i)])) break;
    (void)program.stream_end();
}

// It hears its inputs as well. Of such a run no bars go by together.
template<class P>
struct Ordinary : P {
    int inputs = 0; // an empty function could be taken for the engine's own
    void on_native_input(const Bar&, const NativeInputContext&) override { ++inputs; }
};

int stretched = 0, traded = 0, kept = 0;

template<class P>
bool compare(const Case& run, const Program::Questions& asks, int first, int every) {
    scenario = run.name;
    const int before = failures;
    P calm, restless;
    Ordinary<P> ordinary;
    restless.restless = true;
    std::vector<P*> compared{&calm};
    if (every == 1 || every == 3 || every >= 50) compared.push_back(&restless);
    std::vector<Program*> all{&ordinary};
    all.insert(all.end(), compared.begin(), compared.end());
    // A host whose run went to its end takes the same bars once more.
    for (int number = 1; number <= (every == 3 ? 2 : 1); ++number) {
        for (Program* program : all) {
            program->asks = asks;
            program->first = first;
            program->every = every;
            program->way = run.way;
            program->room = run.room;
            program->trails = run.trails;
            program->opens = run.opens;
            program->opening = run.opening;
            play(*program, run, number);
        }
        CHECK(ordinary.inputs > 0 && ordinary.together == 0);
        stretched += calm.together;
        traded += calm.traded;
        kept += calm.kept;
        for (const P* program : compared) {
            CHECK(program->seen.size() == ordinary.seen.size());
            std::size_t bar = 0, row = 0;
            while (bar < program->seen.size() && bar < ordinary.seen.size()
                   && program->seen[bar] == ordinary.seen[bar]) ++bar;
            const bool reads_the_same = bar == program->seen.size();
            if (!reads_the_same) std::printf("  every %d: bar %zu reads otherwise\n", every, bar);
            CHECK(reads_the_same);
            CHECK(program->told.size() == ordinary.told.size());
            while (row < program->told.size() && row < ordinary.told.size()
                   && program->told[row] == ordinary.told[row]) ++row;
            const bool is_told_the_same = row == program->told.size();
            if (!is_told_the_same)
                std::printf("  every %d: question %d at bar %d has another answer\n", every,
                            program->told[row].what, program->told[row].bar);
            CHECK(is_told_the_same);
        }
        const Bar& last = run.bars->back();
        const auto end = ordinary.ending(last);
        for (P* program : compared) {
            const bool leaves_the_same = program->ending(last) == end;
            if (!leaves_the_same)
                std::printf("  every %d, first %d: another run is left\n", every, first);
            CHECK(leaves_the_same);
        }
        if (calm.native_state().kind != NativeLifecycleKind::Completed) break;
    }
    return failures == before;
}

bool same(const Case& run, const Program::Questions& asks, int first, int every) {
    return run.opening == Opening::Unheard ? compare<Program>(run, asks, first, every)
                                           : compare<Opener>(run, asks, first, every);
}

NativeRunSpec quiet_spec(const char* key) {
    auto s = spec(key, .5);
    s.close_execution = NativeCloseExecution::NextEligiblePoint;
    s.event_retention = NativeEventRetention::Window;
    s.report_policy = NativeReportPolicy::KernelRecorded;
    return s;
}

NativeRunSpec series_spec(const char* key, std::initializer_list<const char*> higher) {
    auto s = quiet_spec(key);
    for (const char* tf : higher) {
        s.subscriptions.emplace_back();
        s.subscriptions.back().tf = tf;
    }
    return s;
}

void run_all() {
    const auto always = [](std::int64_t) { return true; };
    // Over midnight.
    const auto evening = T + kDay - 240 * kMinute;
    const auto minutes = feed(600, evening, kMinute, always), few = feed(300, T, kMinute, always);
    const auto hours = feed(400, T, 60 * kMinute, always);
    const auto parted = feed(900, T, kMinute, [](std::int64_t at) {
        const auto minute = at % kDay / kMinute;
        return (minute >= 540 && minute < 720) || (minute >= 780 && minute < 1020);
    });
    // Now and then three of them are missing.
    const auto torn = feed(500, evening, kMinute, [](std::int64_t at) { return at / kMinute % 97 > 2; });

    std::vector<Case> cases;
    cases.push_back({"minutes", quiet_spec("minutes"), &minutes});
    auto s = quiet_spec("percent-margin");
    s.fee_kind = NativeFeeKind::Percent;
    s.fee_value = .05;
    s.margin = NativeMarginModel{.25, .25, .2, .2, 1.0};
    cases.push_back({"percent-margin", s, &minutes});
    s = quiet_spec("second-currency");
    s.account_fx = 31.5;
    cases.push_back({"second-currency", s, &minutes});
    s = quiet_spec("parted-day");
    s.session = "0900-1200,1300-1700";
    cases.push_back({"parted-day", s, &parted});
    cases.push_back({"torn", quiet_spec("torn"), &torn});
    // Labels of the feed's own: they rise, now by more than a minute and now by less.
    auto stamped = minutes;
    for (std::size_t i = 0; i < stamped.size(); ++i)
        stamped[i].timestamp += static_cast<std::int64_t>(i * 7 % 50) * 1000;
    s = quiet_spec("feed-labels");
    s.slot_label_policy = NativeSlotLabelPolicy::FeedTolerant;
    s.risk = NativeRiskLimits{};
    s.risk->max_drawdown = NativeLossLimit{40.0, false};
    s.risk->max_intraday_loss = NativeLossLimit{12.0, false};
    cases.push_back({"feed-labels", s, &stamped});
    s = quiet_spec("hours");
    s.input_tf = s.script_tf = "60";
    cases.push_back({"hours", s, &hours});
    // Most bars only join the program's higher ones. The last bar of an hour can be missing too.
    cases.push_back({"series", series_spec("series", {"60", "240", "D"}), &minutes});
    s = series_spec("series-parted-day", {"60", "240", "D"});
    s.session = "0900-1200,1300-1700";
    cases.push_back({"series-parted-day", s, &parted});
    cases.push_back({"series-torn", series_spec("series-torn", {"30", "60"}), &torn});
    s = quiet_spec("five");
    s.script_tf = "5";
    cases.push_back({"five", s, &minutes, false, false});
    s = quiet_spec("loss-limit");
    s.risk = NativeRiskLimits{};
    s.risk->max_drawdown = NativeLossLimit{40.0, false};
    s.risk->max_intraday_loss = NativeLossLimit{12.0, false};
    cases.push_back({"loss-limit", s, &minutes});
    cases.push_back({"loss-limit-sold", s, &minutes, false, true, -1.0});
    cases.push_back({"loss-limit-opening", s, &minutes, false, true, 1.0, false, Opening::Asks});
    cases.push_back({"trailing-stop", quiet_spec("trailing-stop"), &minutes, false, true, 1.0, true});
    // One that starts at its own call takes a number of the driver's there.
    s = quiet_spec("trail-at-call");
    s.order_rules.trail_counts_call = true;
    cases.push_back({"trail-at-call", s, &minutes, false, true, 1.0, true});
    // A bar can take it out again behind the opening that brought it in.
    Case tight{"tight", quiet_spec("tight"), &minutes, false, false};
    tight.room = .04;
    cases.push_back(tight);
    s = quiet_spec("opening");
    cases.push_back({"opening-looks", s, &minutes, false, true, 1.0, false, Opening::Looks});
    cases.push_back({"opening-asks", s, &minutes, false, true, 1.0, false, Opening::Asks});
    s.open_bar_view = NativeOpenBarView::OpenOnly;
    cases.push_back({"opening-only", s, &minutes, false, true, 1.0, false, Opening::Asks});
    // Rates that change at an opening and inside a bar.
    NativeFxCurve rates;
    for (int k = 1; k <= 15; ++k) {
        rates.effective_from_ms.push_back(evening + k * 37 * kMinute + k % 3 * 20000);
        rates.account_per_quote.push_back(31.0 + k % 4 * .25);
    }
    Case rated{"rates", quiet_spec("rates"), &minutes};
    rated.rates = &rates;
    rated.spec.account_fx = 31.5;
    rated.spec.risk = NativeRiskLimits{};
    rated.spec.risk->max_drawdown = NativeLossLimit{1240.0, false};
    rated.spec.risk->max_intraday_loss = NativeLossLimit{372.0, false};
    cases.push_back(rated);
    rated.name = "rates-at-open";
    rated.spec.account_fx_at_bar_open = true;
    cases.push_back(rated);
    Case summary{"summary", quiet_spec("summary"), &minutes};
    summary.summary = true;
    cases.push_back(summary);
    Case folding{"folds", quiet_spec("folds"), &minutes};
    folding.spec.slot_label_policy = NativeSlotLabelPolicy::FeedTolerant;
    folding.folds = true;
    cases.push_back(folding);
    // A run that keeps every event has a row for each price, and one that keeps commands none.
    s = quiet_spec("full-journal");
    s.event_retention = NativeEventRetention::Full;
    cases.push_back({"full-journal", s, &few});
    s = quiet_spec("commands");
    s.event_retention = NativeEventRetention::Commands;
    cases.push_back({"commands", s, &few});
    s = quiet_spec("host-recorded");
    s.report_policy = NativeReportPolicy::HostRecorded;
    cases.push_back({"host-recorded", s, &few});
    s = quiet_spec("every-look");
    s.report_every_look = true;
    cases.push_back({"every-look", s, &few, false, false});
    cases.push_back({"stream", quiet_spec("stream"), &few, true, false});
    // Three units need more than there is here. So what is bought at a close brings a margin call
    // there, and the cost of that waits for the next price.
    s = quiet_spec("short-of-money");
    s.initial_capital = 130;
    s.fee_value = .01;
    s.margin = NativeMarginModel{0, 0, .5, .5, 1.0};
    s.margin->margin_call_covers_cost = false;
    cases.push_back({"short-of-money", s, &few, false, false});
    // Once more with a call that waits. Its turn comes behind the calculation that has bought.
    s.identity.session_key = "short-of-money-waits";
    s.order_rules.account_closes_wait = true;
    cases.push_back({"short-of-money-waits", s, &few, false, false});
    // And where what a calculation sends trades right behind it, in a round on the close.
    s.identity.session_key = "short-on-the-close";
    s.close_execution = NativeCloseExecution::AfterCalculation;
    cases.push_back({"short-on-the-close", s, &few, false, false});
    // That round is there at every bar, for the orders at market or for all.
    s = quiet_spec("on-the-close");
    s.close_execution = NativeCloseExecution::AfterCalculation;
    cases.push_back({"on-the-close", s, &few});
    s.identity.session_key = "all-on-the-close";
    s.order_rules.priced_orders_on_close = true;
    cases.push_back({"all-on-the-close", s, &few});
    // Its number lies between a calculation and the next opening, and both are told to a program.
    s = quiet_spec("opening-on-the-close");
    s.close_execution = NativeCloseExecution::AfterCalculation;
    cases.push_back({"opening-looks-on-the-close", s, &few, false, true, 1.0, false, Opening::Looks});
    cases.push_back({"opening-asks-on-the-close", s, &few, false, true, 1.0, false, Opening::Asks});
    s = series_spec("series-on-the-close", {"60"});
    s.close_execution = NativeCloseExecution::AfterCalculation;
    cases.push_back({"series-on-the-close", s, &few});

    // One question after the other, on every second bar, every third and so on.
    Program::Questions all, reads;
    for (int i = 0; i < static_cast<int>(kFirstEnd); ++i) {
        all.push_back({static_cast<Ask>(i)});
        if (i < static_cast<int>(kFirstOrder)) reads.push_back(all.back());
    }
    // A bar with orders alone still owes the most of it. Each question comes behind such bars: in
    // the call of one, at the next bar, and with a bar between them in which nobody asks.
    Program::Questions with_orders;
    for (const auto& question : all) {
        const Ask what = question.front();
        for (const auto& bar : Program::Questions{{Ask::Resend}, {Ask::Resend}, {Ask::Resend, what},
                                                  {Ask::Resend}, {what}, {Ask::Resend}, {}, {what}})
            with_orders.push_back(bar);
    }
    // One takes an order back that came in an earlier call, and reads the book in the same call.
    Program::Questions taken_back;
    for (const Ask reads : {Ask::Working, Ask::Position, Ask::LotValues, Ask::OrderEvents, Ask::Broker})
        for (const auto& bar : Program::Questions{{Ask::Submit}, {Ask::Resend}, {}, {Ask::Cancel, reads},
                                                  {Ask::Resend}, {reads}})
            taken_back.push_back(bar);
    for (const auto& run : cases) {
        const int before = stretched, size = static_cast<int>(run.bars->size());
        traded = kept = 0;
        for (const int every : {1, 2, 3, 5, 7, 50}) {
            (void)same(run, all, every / 2, every);
            const int behind = stretched;
            (void)same(run, reads, every - 1, every);
            // A question alone doesn't part them. If it did, one bar would go the ordinary way
            // behind each, and of two runs with a question on every second bar half would.
            // A stop that follows the price parts them on its own.
            if (every == 2 && run.rests && !run.trails && run.opening != Opening::Asks)
                CHECK(stretched - behind > size * 2 / 3);
        }
        // The closes that it sends anew meet their lots at the next opening.
        for (const int every : {1, 3}) (void)same(run, {{Ask::Resend}}, 1, every);
        // The same with both digests read at every bar.
        (void)same(run, {{Ask::Broker, Ask::Continuation, Ask::Resend}}, 1, 1);
        (void)same(run, with_orders, 1, 1);
        (void)same(run, taken_back, 1, 1);
        // Most bars go by together where they can. Else this test looks at nothing.
        CHECK(!run.rests || stretched - before > size);
        // So does a bar on whose way something has traded, from the corner behind it on. What trades
        // on a close has left another place behind it, and there the next bar goes the ordinary way.
        if (run.rests && !run.trails && run.opening != Opening::Asks
            && run.spec.close_execution == NativeCloseExecution::NextEligiblePoint)
            CHECK(kept * 4 > traded * 3);
    }
    // Each question alone, so that no other one has written anything down before it.
    const Case alone{"alone", quiet_spec("alone"), &few};
    auto opens = alone;
    opens.name = "alone-opening";
    opens.opening = Opening::Asks;
    for (const auto& question : all)
        for (const int every : {3, 10}) {
            (void)same(alone, {question}, 4, every);
            (void)same(opens, {question}, 4, every);
        }
    // An order that was sent rests at the calculation behind it, and the digest tells of that,
    // also if nobody asked there.
    for (const int every : {2, 3, 10})
        (void)same(alone, {{Ask::Submit}, {Ask::Broker}, {Ask::Cancel}, {Ask::Resend}, {Ask::Broker}}, 4,
                   every);
    // An order at each bar that trades at the next one.
    (void)same(alone, {{Ask::Market}}, 4, 1);
    // A selected window counts its bars on its own.
    Case window{"window", quiet_spec("window"), &few};
    window.opens = 100;
    (void)same(window, with_orders, 102, 1);
    folding.name = "alone-folds";
    folding.bars = &few;
    // A program that ends its run, at once or behind a question in the same call.
    const std::vector<std::vector<Ask>> ends{
        {Ask::Throw}, {Ask::Lots, Ask::Throw}, {Ask::Submit, Ask::Throw}, {Ask::Abort},
        {Ask::Lots, Ask::Abort}, {Ask::Abort, Ask::Continuation}, {Ask::Abort, Ask::Throw}};
    for (const auto& end : ends)
        for (const int at : {0, 1, 2, 3, 4, 5, 23, 150, 298, 299}) {
            (void)same(alone, {end}, at, 1000);
            (void)same(opens, {end}, at, 1000);
            (void)same(folding, {end}, at, 1000);
        }
    // Or behind an order, and so many bars with orders alone before it.
    for (const Ask end : {Ask::Throw, Ask::Abort})
        for (const int sent : {1, 2, 23, 297, 298}) {
            Program::Questions until(static_cast<std::size_t>(sent), std::vector<Ask>{Ask::Resend});
            until.push_back({Ask::Resend, end});
            (void)same(alone, until, 1, 1);
            (void)same(folding, until, 1, 1);
        }
}

// No price here comes near a stop or a goal.
std::vector<Bar> level_bars() {
    std::vector<Bar> bars;
    for (int i = 0; i < 100; ++i) bars.push_back({100, 100.1, 99.9, 100, 1, T + i * kMinute});
    return bars;
}

// At the second bar's opening it buys, and from there on it sends its stop and its goal anew at
// every bar. The first bar has none before it and the last one none behind it. The other 98 go
// by without the ordinary way, the second from its opening on. That one takes its call as on the
// ordinary way. The 97 behind it have orders alone in theirs, and that doesn't part them. Nor do
// limits of the run that look at each opening and at each close, as long as none is near.
void sent_anew() {
    const auto level = level_bars();
    for (const bool limited : {false, true}) {
        auto s = quiet_spec("sent-anew");
        if (limited) {
            s.risk = NativeRiskLimits{};
            s.risk->max_drawdown = NativeLossLimit{40.0, false};
            s.risk->max_intraday_loss = NativeLossLimit{12.0, false};
        }
        Program program;
        program.asks = {{Ask::Resend}};
        program.first = 1;
        order_action::TradeWork work;
        auto* const before = std::exchange(order_action::TradeWork::active, &work);
        play(program, {"sent-anew", s, &level}, 1);
        order_action::TradeWork::active = before;
        CHECK(program.native_state().kind == NativeLifecycleKind::Completed);
        CHECK(program.bars == 100 && program.together == 98 && program.still == 97);
        // Only a library with assertions counts its work. The steps of the orders show whether this
        // one does.
        CHECK(work.order_bars == (work.journal_steps ? 97U : 0U));
    }
}

// It says that it has no notice of its fills, and it has no other hook either. So nobody but the
// orders is there on the way of a bar, and it sees at the next close what has traded. At every third
// it can send a stop and a goal, so near that the price often comes to them inside a bar.
struct Unheard : Program {
    static inline bool guards = false;
    void on_native_run_begin() override {
        Program::on_native_run_begin();
        NativeExecutionConsumer::bound(*this).declare_hook(NativeExecutionConsumer::HostHook::Applied, false);
    }
    void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
        Program::on_native_bar(bar, context);
        if (!guards || bars % 3) return;
        (void)cancel_all();
        (void)submit({no::Flatten{}, "stop", "", no::Stop{bar.close - .04}});
        (void)submit({no::Flatten{}, "goal", "", no::Limit{bar.close + .04}});
    }
};

// It buys at every bar, and each order trades at the next one's opening. So every bar is walked up
// to there or to the corner behind it, and from that price on it goes by, with the order of its own
// call. The second one keeps its digest whole, as on the ordinary way, and the 97 behind it by what
// is new. If the program hears of no fill, the 98 are walked for the orders alone, also with limits
// of the run that are far away. Every fill is one of an opening, and the context stands there
// already or isn't written: none moves it.
void trades_at_every_bar() {
    const auto level = level_bars();
    const auto trades = [&](Program& program, bool heard, const std::optional<NativeRiskLimits>& risk) {
        program.asks = {{Ask::Market}};
        auto s = quiet_spec("trades-at-every-bar");
        s.risk = risk;
        order_action::TradeWork work;
        auto* const before = std::exchange(order_action::TradeWork::active, &work);
        play(program, {"trades-at-every-bar", s, &level}, 1);
        order_action::TradeWork::active = before;
        CHECK(program.native_state().kind == NativeLifecycleKind::Completed);
        CHECK(program.bars == 100 && program.together == 98 && program.still == 97);
        CHECK(work.order_bars == (work.journal_steps ? 97U : 0U));
        CHECK(work.unheard_bars == (work.journal_steps && !heard ? 98U : 0U));
        CHECK(NativeExecutionConsumer::bound(program).fill_work().moved == 0);
    };
    NativeRiskLimits far;
    far.max_drawdown = far.max_intraday_loss = NativeLossLimit{50.0, true};
    for (const auto& risk : {std::optional<NativeRiskLimits>{}, std::optional<NativeRiskLimits>{far}}) {
        Program program;
        trades(program, true, risk);
        Unheard unheard;
        trades(unheard, false, risk);
    }
}

// A quiet bar moves neither the position nor the money, so a program can read both at every bar
// and its bars go by all the same.
void reads_its_position() {
    const auto level = level_bars();
    Program program;
    program.asks = {{Ask::Position, Ask::Marked}};
    play(program, {"reads-its-position", quiet_spec("reads-its-position"), &level}, 1);
    CHECK(program.native_state().kind == NativeLifecycleKind::Completed);
    CHECK(program.bars == 100 && program.still == 98);
}

// It reads its hour at every bar. The bar that completes one and the bar behind it go the
// ordinary way, and here that is one pair. So does the second bar of the run: the first one only
// opens the hour and can't say yet how many behind it join it (feed_ratio_mode).
void joins_an_hour() {
    const auto level = level_bars();
    Program program;
    program.asks = {{Ask::Series}};
    play(program, {"joins-an-hour", series_spec("joins-an-hour", {"60"}), &level}, 1);
    CHECK(program.native_state().kind == NativeLifecycleKind::Completed);
    CHECK(program.bars == 100 && program.still == 95);
}

// Three days of a hundred minutes each. Every bar closes three ticks lower than it opens.
std::vector<Bar> falling_days() {
    std::vector<Bar> bars;
    for (int i = 0; i < 300; ++i) {
        const double open = (10000 - 3 * i) / 100.0, close = (10000 - 3 * (i + 1)) / 100.0;
        bars.push_back({open, open, close, close, 1, T + i / 100 * kDay + i % 100 * kMinute});
    }
    return bars;
}

// The loss of a day begins anew at its first opening, and there the day before is counted. So that
// bar goes the ordinary way, and so does the last one of a day. On each day a stop takes two units
// out, two points lower than they were bought, and with its fees and the open lot the day loses
// about seven. The limit of fifteen would only be reached on the third day, if the first two were
// counted in. A limit of two lost days in a row lets nothing open from the third day on.
void over_three_days() {
    const auto falling = falling_days();
    for (const bool in_a_row : {false, true}) {
        Case run{"three-days", quiet_spec("three-days"), &falling};
        run.room = 2;
        run.spec.risk = NativeRiskLimits{};
        run.spec.risk->max_intraday_loss = NativeLossLimit{15.0, false};
        if (in_a_row) run.spec.risk->max_consecutive_loss_days = 2;
        (void)compare<Program>(run, {{Ask::Resend}}, 1, 1);
        (void)compare<Program>(run, {{Ask::Risk}}, 0, 1);
        Program program;
        program.asks = {{Ask::Resend}};
        program.first = 1;
        program.room = run.room;
        play(program, run, 1);
        CHECK(program.native_state().kind == NativeLifecycleKind::Completed);
        CHECK(program.bars == 300 && program.together >= 280 && program.together <= 3 * 98);
        const auto risk = program.native_risk_state();
        CHECK(risk.consecutive_loss_days == 2 && risk.blocked == in_a_row);
    }
}

// It hears no inputs until something of its own trades.
struct Wakes : Ordinary<Program> {
    void on_native_run_begin() override {
        Program::on_native_run_begin();
        hear(false);
    }
    void on_native_applied(const no::ExecutionAppliedEvent& event,
                           const NativeDecisionContext& context) override {
        hear(true);
        Program::on_native_applied(event, context);
    }
    void hear(bool each) {
        NativeExecutionConsumer::bound(*this).declare_hook(NativeExecutionConsumer::HostHook::Input, each);
    }
};

// That is at the second bar's opening. So it is called at every input behind that bar.
void hears_again() {
    const auto level = level_bars();
    Wakes program;
    play(program, {"hears-again", quiet_spec("hears-again"), &level}, 1);
    CHECK(program.native_state().kind == NativeLifecycleKind::Completed);
    CHECK(program.bars == 100 && program.inputs == 98);
}

// It asks in the notice of each fill as well, ahead of its own orders there and behind them. The
// bar before is over then, whatever it still owes, and this one stands at its opening or on its way.
struct Noticer : Program {
    static inline Ask noticed = Ask::Count; // nothing
    void on_native_applied(const no::ExecutionAppliedEvent& event,
                           const NativeDecisionContext& context) override {
        ask(noticed, current_bar_);
        Program::on_native_applied(event, context);
        ask(noticed, current_bar_);
    }
};

// Where every bar trades, one walked bar follows the other. Each question comes in a notice there,
// and in the program's own call ahead of an order and behind one.
void asks_where_bars_trade() {
    const auto always = [](std::int64_t) { return true; };
    const auto minutes = feed(90, T + kDay - 60 * kMinute, kMinute, always);
    const auto two_days = feed(70, T + kDay - 30 * kMinute, kMinute, always);
    auto margin = quiet_spec("trades-margin");
    margin.fee_kind = NativeFeeKind::Percent;
    margin.fee_value = .05;
    margin.margin = NativeMarginModel{.25, .25, .2, .2, 1.0};
    auto own = quiet_spec("trades-own-curve");
    own.report_policy = NativeReportPolicy::HostRecorded;
    auto journal = quiet_spec("trades-full-journal");
    journal.event_retention = NativeEventRetention::Full;
    // The twelfth fill of a day closes everything, and nothing opens before the next day. So does a
    // day's loss of 12, and each fill costs a half.
    auto fills = quiet_spec("trades-most-fills");
    fills.risk = NativeRiskLimits{};
    fills.risk->action = NativeRiskAction::FlattenAndBlock;
    auto loss = fills;
    loss.identity.session_key = "trades-most-loss";
    fills.risk->max_fills_per_day = 12;
    loss.risk->max_intraday_loss = NativeLossLimit{.12, true};
    // Both once more: that close can wait for its turn, and the loss can be asked at each price.
    auto waiting = fills, at_each_price = loss;
    waiting.identity.session_key = "trades-fills-wait";
    waiting.order_rules.account_closes_wait = true;
    at_each_price.identity.session_key = "trades-loss-at-each-price";
    at_each_price.order_rules.day_loss_at_each_price = true;
    // Where orders trade on the close, a close that waits can have its turn among them.
    auto on_close = waiting;
    on_close.identity.session_key = "trades-on-the-close";
    on_close.close_execution = NativeCloseExecution::AfterCalculation;
    // There is money for two units, and it buys more. The margin calls wait, and none covers its own
    // cost. So one can still be there at the next opening.
    auto poor = quiet_spec("trades-short-of-money");
    poor.initial_capital = 130;
    poor.fee_value = .01;
    poor.margin = NativeMarginModel{0, 0, .5, .5, 1.0};
    poor.margin->margin_call_covers_cost = false;
    poor.order_rules.account_closes_wait = true;
    // The program hears of a bar's fills at the bar's next price, and the account looks there. Once more
    // where money is short and the loss of a day is limited, so that such a look has something to find.
    auto later = quiet_spec("trades-told-later"), short_later = poor;
    short_later.identity.session_key = "trades-told-later-short-of-money";
    short_later.risk = loss.risk;
    later.order_rules.fills_told_at_next_price = short_later.order_rules.fills_told_at_next_price = true;
    const Case cases[] = {
        {"trades", quiet_spec("trades"), &minutes},
        {"trades-margin", margin, &minutes},
        {"trades-own-curve", own, &minutes},
        {"trades-full-journal", journal, &minutes},
        {"trades-series", series_spec("trades-series", {"30"}), &minutes},
        {"trades-most-fills", fills, &two_days},
        {"trades-most-loss", loss, &two_days},
        {"trades-fills-wait", waiting, &two_days},
        {"trades-loss-at-each-price", at_each_price, &two_days},
        {"trades-on-the-close", on_close, &two_days},
        {"trades-short-of-money", poor, &minutes},
        {"trades-told-later", later, &minutes},
        {"trades-told-later-short-of-money", short_later, &two_days},
        {"trades-trail", quiet_spec("trades-trail"), &minutes, false, true, 1.0, true},
    };
    const auto look = [](const Case& run, const Program::Questions& asks) {
        if (!compare<Noticer>(run, asks, 0, 1))
            std::printf("  in a notice: question %d, in the call: %d\n", static_cast<int>(Noticer::noticed),
                        static_cast<int>(asks.front().front()));
    };
    for (const auto& run : cases) {
        for (int i = 0; i < static_cast<int>(Ask::Count); ++i) {
            const Ask what = static_cast<Ask>(i);
            // An order in a notice brings another notice, and so on.
            const bool sends = what >= kFirstOrder && what < Ask::Acknowledge;
            Noticer::noticed = sends ? Ask::Count : what;
            look(run, {{Ask::Market}});
            look(run, {{Ask::Market}, {Ask::Resend}, {}});
            Noticer::noticed = Ask::Count;
            look(run, {{Ask::Market, what}});
            look(run, {{what, Ask::Market}});
            look(run, {{Ask::Market}, {Ask::Market, what}, {what}, {Ask::Market}, {}});
        }
    }
    // The same program without a notice. What it asks comes in its own call alone.
    for (const auto& run : cases) {
        if (run.trails) continue; // its exits come in its notices
        for (const bool guards : {false, true}) {
            Unheard::guards = guards;
            for (int i = 0; i < static_cast<int>(Ask::Count); ++i) {
                const Ask what = static_cast<Ask>(i);
                const Program::Questions now_and_then{{Ask::Market}, {what, Ask::Market}, {what},
                                                      {Ask::Market}, {}};
                if (!compare<Unheard>(run, {{Ask::Market, what}}, 0, 1)
                    || !compare<Unheard>(run, now_and_then, 0, 1))
                    std::printf("  nobody hears of the fills, guards %d: question %d\n", guards, i);
            }
        }
    }
    Unheard::guards = false;
}

// A report point has room for so many orders. The first one that finds none is mixed at once, where
// all others wait for a reader. In a run with a higher series the lots lie in the same room, and
// here it is full at a late bar, one that only the orders hear of. Each of these runs asks for the
// digest of the last point once, at another one of the late bars.
void outgrows_its_room() {
    const auto minutes = feed(160, T + kDay - 60 * kMinute, kMinute, [](std::int64_t) { return true; });
    const Case run{"outgrows-its-room", series_spec("outgrows-its-room", {"30"}), &minutes};
    Unheard program;
    program.asks = {{Ask::Market, Ask::Submit}};
    play(program, run, 1);
    CHECK(program.native_state().kind == NativeLifecycleKind::Completed);
    // The point behind the last bar is mixed for the report.
    CHECK(NativeExecutionConsumer::bound(program).mixed_digests() > 1);
    for (std::size_t late = 140; late < minutes.size(); ++late) {
        Program::Questions asks(late + 1, {Ask::Market, Ask::Submit});
        asks.back() = {Ask::Broker};
        CHECK(compare<Unheard>(run, asks, 0, 1));
    }
}

struct Short {
    // The name of each fill, its bar, and the units that it opens and closes.
    std::vector<std::tuple<std::string, int, double, double>> fills;
    std::vector<std::uint64_t> words; // the digests, and the report
    int together = 0;
};

// At the close of the eleventh bar it buys or sells 250 units, at 100. The twelfth bar goes ten
// its way, and all others stand still.
template<class P>
Short sell_or_buy_too_much(double way, bool asks) {
    std::vector<Bar> bars;
    for (int i = 0; i < 100; ++i) {
        const double open = i > 11 ? 100 + way * 10 : 100, close = i > 10 ? 100 + way * 10 : 100;
        bars.push_back({open, std::max(open, close), std::min(open, close), close, 1, T + i * kMinute});
    }
    auto s = quiet_spec("short-at-the-close");
    s.fee_value = 100;
    s.margin = NativeMarginModel{0, 0, .5, .5, 1.0};
    s.margin->margin_call_covers_cost = false;
    P host;
    const auto& run = NativeExecutionConsumer::bound(host);
    Short out;
    Words words;
    host.calculation = [&](Host& h) {
        out.together += NativeExecutionConsumerProbe::goes_by(run);
        if (asks) words(h.broker_state_hash(), h.native_continuation_hash());
        if (h.calculations == 11) (void)apply(h, put(h, tx(250 * way)));
    };
    host.notification = [&](Host&, const no::ExecutionAppliedEvent& fill) {
        CHECK(fill.resolved_price == 100);
        out.fills.emplace_back(fill.request().label, fill.interval_index(), fill.opened_units,
                               fill.closed_units);
    };
    REQUIRE(host.configure_native(s).status == NativeSetupStatus::Applied);
    host.run(bars.data(), static_cast<int>(bars.size()));
    completed(host);
    words(host.broker_state_hash(), host.native_continuation_hash());
    write_report(words, host);
    out.words = std::move(words.list);
    return out;
}

// Half of a position's worth is required, and each fill costs 100. Source of the calls:
// docs/pages/native-engine.md, "A margin call sells the shortage times `margin_call_multiple`"
// and "With `margin_call_covers_cost = false` a call leaves its cost out. What the cost takes is
// then met at the next price at which the account looks".
//   the close:         9900 against 12500, and 2600 / 50 = 52
//   the next opening:  9800 against  9900, and  100 / 50 = 2
//   its first corner:  9700 against  9800, and  100 / 50 = 2, for it is at 100 as well
//   ten farther on:    9600 + 194 x 10 is enough for 194 x 55, or for 194 x 45
// So the bar behind that close can't go by with others. The first bar and the last one never do.
void short_at_the_close() {
    for (const double way : {1.0, -1.0})
        for (const bool asks : {false, true}) {
            const auto calm = sell_or_buy_too_much<Host>(way, asks);
            const auto ordinary = sell_or_buy_too_much<Ordinary<Host>>(way, asks);
            const decltype(calm.fills) fills{{"open", 10, 250 * way, 0},
                                             {"Margin call 0", 10, 0, 52},
                                             {"Margin call 1", 11, 0, 2},
                                             {"Margin call 2", 11, 0, 2}};
            CHECK(calm.fills == fills && ordinary.fills == fills);
            CHECK(calm.words == ordinary.words);
            CHECK(calm.together == 97 && ordinary.together == 0);
        }
}

// The price climbs a tick a bar for 200 bars and then falls three a bar. A band of the limits, drawn
// at the bottom, holds the whole climb, and the drawdown counts from the top that is made inside of
// it: two units may lose 10.01, so 5.005 a unit. The first close beyond that is the one behind 167
// bars of 3 ticks, 5.01 from the top.
void falls_behind_a_climb() {
    for (const int side : {1, -1}) {
        std::vector<Bar> bars;
        int ticks = 0;
        const auto price = [&] { return (10000 + side * ticks) / 100.; };
        for (int i = 0; i < 400; ++i) {
            const double from = price();
            ticks += i < 200 ? 1 : -3;
            const double to = price();
            bars.push_back({from, std::max(from, to), std::min(from, to), to, 1., T + i * kMinute});
        }
        auto spec = quiet_spec("climb");
        spec.risk = NativeRiskLimits{};
        spec.risk->max_drawdown = NativeLossLimit{10.01, false};
        spec.risk->action = NativeRiskAction::FlattenAndBlock;
        Program program;
        program.way = side;
        program.room = 50; // no price comes to its exits
        play(program, {"climb", spec, &bars}, 1);
        CHECK(program.together > 350);
        REQUIRE(program.trade_count() == 1);
        const auto trade = program.get_trade(0);
        CHECK(trade.exit_bar_index == 199 + 167);
        CHECK(trade.exit_price == (10000 + side * (200 - 501)) / 100.);
    }
}

// Where the account's closes wait, there is one more look behind each call that asked something. Where
// every price asks for the loss of a day, that look takes the limits' own band away. The bars go by the
// one that was kept, though one that is drawn at their opening wouldn't hold them.
void by_a_kept_band(const char* name, const std::vector<Bar>& bars, double most) {
    Case run{name, quiet_spec(name), &bars};
    run.spec.risk = NativeRiskLimits{};
    run.spec.risk->max_drawdown = NativeLossLimit{most, false};
    run.spec.order_rules.day_loss_at_each_price = run.spec.order_rules.account_closes_wait = true;
    run.room = 5; // no price comes to its exits
    const int before = stretched;
    for (const int every : {1, 2, 3}) (void)same(run, {{Ask::Broker}}, 1, every);
    CHECK(stretched - before > 4 * 90); // the last of them plays twice
}

// Ten bars fall a tick each. Every bar behind them opens a tick above the last close and gains one
// more, so soon each opening brings a new highest equity.
void opens_at_a_new_top() {
    std::vector<Bar> bars;
    for (int i = 0, close = 10000; i < 100; ++i) {
        const int from = i < 10 ? close : close + 1, to = i < 10 ? from - 1 : from + 1;
        bars.push_back({from / 100., std::max(from, to) / 100., std::min(from, to) / 100., to / 100., 1.,
                        T + i * kMinute});
        close = to;
    }
    by_a_kept_band("new-top", bars, 40);
}

// Two units may lose 4 here, so 200 ticks. Each bar opens 60 ticks above the last close and falls 110 from
// there. At its opening half of what can still be lost goes to the way down, and that is less.
void falls_far_from_its_opening() {
    std::vector<Bar> bars;
    for (int i = 0; i < 100; ++i) bars.push_back({100.6, 100.7, 99.5, 100., 1., T + i * kMinute});
    by_a_kept_band("far-fall", bars, 4);
}

// At every eighth call it sends a trail that starts at the very price of that call, and it asks nothing
// there. Two calls later it takes it back, so that the next bars are quiet again.
struct Trailer : Program {
    std::optional<no::RequestHandle> trail;
    const NativeExecutionConsumer* consumer = nullptr;
    int alike = 0; // bars of such a call that go by together with others all the same

    void on_native_run_begin() override {
        Program::on_native_run_begin();
        consumer = static_cast<const NativeExecutionConsumer*>(&execution_consumer());
        trail.reset();
        alike = 0;
    }

    void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
        Program::on_native_bar(bar, context);
        if (bars % 8 == 0) {
            trail = submit({no::Flatten{}, "trail", "", no::Trail{5., bar.close}}).handle;
            alike += NativeExecutionConsumerProbe::still_goes_by(*consumer);
        } else if (bars % 8 == 2 && trail) {
            (void)cancel(*trail);
        }
    }
};

// Where the account looks at halts, the way halts where it first comes to the start of a trail. One that
// is sent at its very start has been there when its call is over. The price rises and never comes back,
// so a trail that still waited for its start would show in the digests that the next call asks for.
void starts_a_trail_at_its_call() {
    std::vector<Bar> bars;
    for (int i = 0, close = 10000; i < 100; ++i, close += 8)
        bars.push_back({(close + 3) / 100., (close + 9) / 100., (close + 2) / 100., (close + 8) / 100., 1.,
                        T + i * kMinute});
    Case run{"trail-at-its-call", quiet_spec("trail-at-its-call"), &bars};
    auto& rules = run.spec.order_rules;
    rules.account_closes_wait = rules.looks_after_each_lot = rules.trail_counts_call = true;
    run.room = 50; // no price comes to its exits
    (void)compare<Trailer>(run, {{Ask::Broker, Ask::Continuation}}, 8, 8);
    Trailer program;
    program.room = run.room;
    play(program, run, 1);
    CHECK(program.alike > 8);
}
}  // namespace

int main() {
    test("sent anew", sent_anew);
    test("trades at every bar", trades_at_every_bar);
    test("reads its position", reads_its_position);
    test("over three days", over_three_days);
    test("joins an hour", joins_an_hour);
    test("hears again", hears_again);
    test("short at the close", short_at_the_close);
    test("asks where bars trade", asks_where_bars_trade);
    test("outgrows its room", outgrows_its_room);
    test("falls behind a climb", falls_behind_a_climb);
    test("opens at a new top", opens_at_a_new_top);
    test("falls far from its opening", falls_far_from_its_opening);
    test("starts a trail at its call", starts_a_trail_at_its_call);
    test("questions", run_all);
    std::printf("%d checks, %d failures, %d bars went by together\n", checks, failures, stretched);
    return failures != 0;
}
