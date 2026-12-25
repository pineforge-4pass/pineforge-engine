// A live run, saved whole and loaded whole (pineforge/save/run.hpp).
//
// The caller can be another program than the one that the script lies in, with a copy
// of this library of its own. So all the work is done behind one virtual call, in the
// copy that the script brought along: what that copy keeps for its thread belongs to
// the run. No exception goes back through that call, only the reason.
#include "save_engine.hpp"
#include "save_requests.hpp"

#include <pineforge/save/orders.hpp>
#include <pineforge/save/run.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace pineforge {
namespace save {

void save_run(const BacktestEngine& run, FileWriter& file, const std::function<void(Writer&)>& first_points) {
    const auto save_into = [&run](FileWriter* place) {
        IExecutionConsumer& driver = NativeExecutionConsumer::bound(run);
        const std::string reason = driver.save_run(run, place);
        if (!reason.empty()) throw Refused(reason);
    };
    save_into(nullptr); // nothing is written of a run that can't be saved
    // These points lie with the caller, so they are written here, ahead of those that
    // the run still has.
    file.part("curve", [&](Writer& out) {
        if (first_points) first_points(out);
        else out.count(0);
    });
    save_into(&file);
}

void load_run(BacktestEngine& run, const Bar* history, int n, const std::string& input_tf,
              const std::string& script_tf, FileReader& file) {
    IExecutionConsumer& driver = NativeExecutionConsumer::bound(run);
    const std::string reason = driver.load_run(run, history, n, input_tf, script_tf, file);
    if (!reason.empty()) throw Refused(reason);
}

} // namespace save

inline namespace engine_script_run_v23 {
namespace {

// Does the work and hands back why it failed, or nothing.
std::string reason_of(const std::function<void()>& work) {
    try {
        work();
        return {};
    } catch (const std::exception& error) {
        return error.what()[0] ? error.what() : "the state of the run could not be read";
    } catch (...) {
        return "the state of the run could not be read";
    }
}

template<class T>
void write_rows(save::Writer& out, const T& rows) {
    out.count(rows.size());
    for (std::size_t i = 0; i < rows.size(); ++i) save::write(out, rows[i]);
}

// Lets `write` go as far as its first byte. Who has nothing to tell throws the reason.
void ask(const std::function<void(save::Writer&)>& write) {
    struct FirstByte final : save::Blocks {
        bool came = false;
        std::string take(std::string_view) override {
            came = true;
            return "that is enough";
        }
    } first;
    save::Writer out(first, 1);
    try {
        write(out);
    } catch (const save::Refused&) {
        if (!first.came) throw;
    }
}

} // namespace

std::string IExecutionConsumer::save_run(const BacktestEngine&, save::FileWriter*) {
    return "this kind of run does not tell what it keeps";
}
std::string IExecutionConsumer::load_run(BacktestEngine&, const Bar*, int, const std::string&, const std::string&,
                                         save::FileReader&) {
    return "this kind of run does not tell what it keeps";
}

std::string NativeExecutionConsumer::save_run(const BacktestEngine& engine, save::FileWriter* file) {
    using save::Refused;
    using save::Writer;
    const auto refuse = [&](bool when, const char* reason) {
        if (when) throw Refused(reason);
    };
    const auto under_way = [&] {
        const auto* running_state = std::get_if<NativeRunning>(&state_);
        refuse(!running_state || running_state->phase != NativeRunPhase::Realtime || !engine.last_error_.empty(),
               "only a live run that is under way is saved");
        refuse(in_callback_ || processing_input_ || draining_notifications_ || consuming_request_ || in_attempt_call_
                   || traded_here() || current_frame_.has_value(),
               "a run is saved between two inputs, and here one is under way");
    };
    const auto check = [&] {
        refuse(selected_epoch_tracked() || active_bar_views_.lower_path, "a run over a chosen window is not saved");
        refuse(!subscriptions_.empty(), "a program with series of other timeframes is not saved yet");
        refuse(engine.report_sink_state_.enabled || closed_trade_report_,
               "a run that writes its report into a file is not saved yet");
        refuse(engine.active_equity_report_mode_ != ReportMode::FULL,
               "a run with a report of sums alone is not saved yet");
        refuse(engine.trace_enabled_ && !engine.trace_buffer_.empty(), "a run with a trace is not saved yet");
        refuse(engine.summary_equity_fold_.first_pass().nonfinite_field != nullptr,
               "the equity of the run is no number any more");
        refuse(!orders_ || !orders_->machine_.orders().empty() || !orders_->machine_.state().at_market.empty()
                   || !orders_->machine_.lots().empty() || !orders_->machine_.cover().empty(),
               "a program with orders of its own is not saved yet");
    };
    const auto write_driver = [&](Writer& out) {
        // The list of days off and short days can grow while a deployment runs. The state
        // looks ahead to its next bar by the list that it has, so it goes with no other.
        out.number(native_run_spec_digest(std::get<NativeRunning>(state_).spec));
        save::each_member(*this, [&out](const auto& member) { save::write(out, member); });
        save::write(out, current_frame_->point);
        save::write(out, current_frame_->acceptance_cutoff);
        save::write(out, active_bar_views_.chart_labels);
        save::write(out, active_bar_views_.chart_only);
        save::write(out, static_cast<const order_machine::Machine&>(orders_->machine_));
        save::write(out, orders_->account_);
        save::write(out, orders_->limits_);
        save::write(out, *requests_.instance_->windows);
        // A run that takes the labels of its bars as they stand reads the calendar's interval for the
        // one instant that its clock holds, and for any other a point without a length. In every
        // other run the clock only spares questions.
        if (uses_raw_label_partition()) save::write(out, clock_.input);
        // How the driver stands now. The state number has it as it was at the last calculation.
        out.number(continuation_hash());
        requests_.rethrow_book_read_failure(); // of an order on the disk that this number reads
    };
    const auto write_engine = [&](Writer& out) {
        engine.take_points(); // the last ones may still wait for somebody who asks
        save::each_member(engine, [&out](const auto& member) { save::write(out, member); });
        const auto& stores = row_stores();
        write_rows(out, stores.equity.view(engine.equity_curve_));
        write_rows(out, stores.hashes.view(engine.broker_state_hashes_));
        // Four marks of the curve lie in these reserved words.
        for (const double mark : engine.report_sink_state_.selected_released_extremes) save::write(out, mark);

        write_rows(out, stores.opens.view(engine.output_open_ms_));
        write_rows(out, stores.ends.view(engine.output_close_ms_));
        write_rows(out, engine.output_series_);
        out.count(engine.output_events_.size());
        for (int i = 0; i < engine.output_events_len(); ++i) {
            BacktestEngine::OutputEvent event;
            std::string_view text;
            engine.output_event_view(i, event, text);
            event.message = std::string(text);
            save::write(out, event);
        }
        save::write(out, engine.output_sequence_);
        save::write(out, engine.output_row_seq_base_);
        save::write(out, engine.output_cleared_sequence_);
        write_rows(out, engine.output_ordinals_);
        write_rows(out, engine.output_constants_);
        write_rows(out, engine.output_constant_written_);
        save::write_open_rows(out, engine.range_end_trades_);
        save::write_requests(out, engine.security_eval_states_);
    };
    const auto write_host = [&](Writer& out) {
        refuse(!engine.save_host_state(out), "only the run of a script is saved, and this is a program");
    };
    const auto write_script = [&](Writer& out) {
        refuse(!engine.save_script_state(out), "the script does not tell what it keeps");
    };
    std::string reason = reason_of(under_way);
    if (!reason.empty()) return reason;
    within_run(const_cast<BacktestEngine&>(engine), [&] {
        reason = reason_of([&] {
            if (!file) {
                // First what no other setting and no other order can change.
                ask(write_host);
                ask(write_script);
            }
            check();
            // Work on the check number that was put off until somebody asks for it is no
            // part of the state. So it is done first, or the run says why it can't be.
            (void)engine.broker_state_hash();
            if (!file) return;
            file->part("driver", write_driver);
            file->part("engine", write_engine);
            file->part("host", write_host);
            file->part("script", write_script);
        });
    });
    return reason;
}

std::string NativeExecutionConsumer::load_run(BacktestEngine& engine, const Bar* history, int n,
                                              const std::string& input_tf, const std::string& script_tf,
                                              save::FileReader& file) {
    using save::Reader;
    using save::Refused;
    if (!history || n < 1) return "a live run begins with a history, and here is none";
    // The start takes the settings in and makes room for the run. One bar is enough
    // for that: all that a longer history would leave behind comes from the file.
    // It finds out which rows of the whole history the run leaves out or joins (date_rows).
    load_bars_ = history;
    load_n_ = n;
    const bool begun = engine.stream_begin(history, 1, input_tf, script_tf);
    load_bars_ = nullptr;
    load_n_ = 0;
    if (!begun) return "the run that the state is loaded into did not begin: " + engine.last_error_;
    detail::ScratchArray<Bar> kept;
    if (left_out_ != 0 || !kept_rows_.empty()) {
        kept.swap(kept_rows_);
        history = kept.data();
        n = static_cast<int>(kept.size());
    }
    const auto read_rows = [](Reader& in, auto& rows, const char* what) {
        if (in.count() != rows.size()) throw Refused(std::string("the script has another number of ") + what);
        for (std::size_t i = 0; i < rows.size(); ++i) {
            auto row = rows[i];
            save::read(in, row);
            rows.set(i, row);
        }
    };
    native_calendar::IntervalStretch held; // by the clock of the saved run
    std::uint64_t stood = 0;               // the number of its driver
    const auto read_driver = [&](Reader& in) {
        if (in.number<std::uint64_t>() != native_run_spec_digest(std::get<NativeRunning>(state_).spec))
            throw Refused("the run has other settings or other listed days than when it was saved");
        save::each_member(*this, [&in](auto& member) { save::read(in, member); });
        save::read(in, current_frame_->point);
        save::read(in, current_frame_->acceptance_cutoff);
        save::read(in, active_bar_views_.chart_labels);
        save::read(in, active_bar_views_.chart_only);
        save::read(in, static_cast<order_machine::Machine&>(orders_->machine_));
        save::read(in, orders_->account_);
        save::read(in, orders_->limits_);
        orders_->spared_.reset(); // of the limits as the start had them
        save::read(in, *requests_.instance_->windows);
        if (uses_raw_label_partition()) save::read(in, held);
        stood = in.number<std::uint64_t>();
        clock_.clear();
    };
    auto& stores = row_stores();
    const auto add_rows = [&](Reader& in, auto& store, auto& tail) {
        for (std::size_t left = in.count(); left; --left) {
            typename std::remove_reference_t<decltype(tail)>::value_type row{};
            save::read(in, row);
            store.prepare(tail, stores.bytes, engine.report_scratch_directory(), engine.scratch_io_policy_for_run());
            tail.push_back(row);
        }
    };
    const auto read_engine = [&](Reader& in) {
        save::each_member(engine, [&in](auto& member) { save::read(in, member); });
        engine.taken_.waiting = 0;
        const auto read_list = [&](auto& store, auto& tail) {
            store.reset(tail, stores.bytes);
            add_rows(in, store, tail);
        };
        add_rows(in, stores.equity, engine.equity_curve_.points_); // behind those that a reader had
        read_list(stores.hashes, engine.broker_state_hashes_);
        for (double& mark : engine.report_sink_state_.selected_released_extremes) save::read(in, mark);

        engine.clear_output_record();
        read_list(stores.opens, engine.output_open_ms_);
        read_list(stores.ends, engine.output_close_ms_);
        for (std::size_t left = in.count(); left; --left) engine.output_series_.push_back(in.number<double>());
        for (std::size_t left = in.count(); left; --left) {
            BacktestEngine::OutputEvent event;
            save::read(in, event);
            engine.output_events_.append(engine, event, event.message);
        }
        save::read(in, engine.output_sequence_);
        save::read(in, engine.output_row_seq_base_);
        save::read(in, engine.output_cleared_sequence_);
        read_rows(in, engine.output_ordinals_, "outputs");
        read_rows(in, engine.output_constants_, "values of its own");
        read_rows(in, engine.output_constant_written_, "values of its own");
        save::read_open_rows(in, engine.range_end_trades_, engine.trades_.scratch_directory());
        save::read_requests(in, engine.security_eval_states_);
        engine.summary_equity_snapshot_valid_ = engine.summary_equity_ratios_ready_ = false;
    };
    std::string reason;
    within_run(engine, [&] {
        reason = reason_of([&] {
            // A run that joins rows of days or longer reads each one at the opening that its stamp
            // stands for. The start has done so with its one row, and here the whole history follows.
            std::vector<Bar> dated;
            if (dated_unit_ != CalendarPeriod::NONE) {
                const auto& symbol = engine.syminfo_;
                const internal::TradingCalendarScope dates(nullptr, nullptr, &symbol);
                dated = internal::dated_rows(history, static_cast<std::size_t>(n), dated_unit_, symbol.timezone,
                                             symbol.session, active_bar_views_.trading_days,
                                             row_stamps_.value_or(internal::RowStamps::plain),
                                             native_calendar::counts_days(script_tf_));
            }
            file.part("curve", [&](Reader& in) {
                stores.equity.reset(engine.equity_curve_.points_, stores.bytes);
                add_rows(in, stores.equity, engine.equity_curve_.points_);
            });
            file.part("driver", read_driver);
            file.part("engine", read_engine);
            file.part("host", [&](Reader& in) {
                if (!engine.load_host_state(in, dated.empty() ? history : dated.data(), n))
                    throw Refused("only the run of a script is loaded, and this is a program");
            });
            file.part("script", [&](Reader& in) {
                if (!engine.load_script_state(in)) throw Refused("the script does not tell what it keeps");
            });
            // Last, because the host's part clears the clock where it counts the dates of the chart.
            if (uses_raw_label_partition()) clock_.input = held;
            // The state number can't tell right here whether the driver came back wrong: its part of
            // that number is the one of the last calculation, and this comes out of the file, too.
            const auto stands = continuation_hash();
            requests_.rethrow_book_read_failure();
            if (stands != stood) throw Refused("the loaded run does not stand where the saved one stood");
        });
    });
    return reason;
}

} // inline namespace engine_script_run_v23
} // namespace pineforge
