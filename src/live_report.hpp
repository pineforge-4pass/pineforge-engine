#pragma once

#include "live_report_patch.hpp"
#include <pineforge/engine.hpp>
#include <pineforge/native_run_spec.hpp>
#include <pineforge/save/run.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace pineforge {
inline namespace engine_script_run_v23 {

// How far the reader of a live report has come: the input of its last read, and the
// four ratios that it shows, with the input that they stand for.
struct LiveReportPlace {
    std::uint64_t cursor = 0;
    bool has_ratios = false;
    std::uint64_t ratios_cursor = 0;
    double sharpe_monthly = 0, sortino_monthly = 0, sharpe_bar = 0, sortino_bar = 0;
};

// A runner-owned view of one live stream, never broker or durable run state.
// Construct a new accumulator when beginning another stream. The first read
// is warmup (cursor zero); subsequent cursors are committed-message counts.
class LiveReportAccumulator {
public:
    // The ratio curve stays resident while it fits. Longer streams read the
    // engine's recorded prefix with the presented last point overlaid.
    explicit LiveReportAccumulator(std::uint64_t ratio_interval = 1);
    // A long stream. The curve for the exact ratios lives in an anonymous
    // scratch file in `scratch_directory` (the engine's curve scratch writer;
    // an empty name selects its default disk directory) and the ratio routine
    // reads it back through one fixed window. When `released` names the
    // stream's own engine, the points this reader has taken also leave that
    // engine's vector, which then holds only the points since the previous
    // read; a read outside the ordinary live route puts them back first. The
    // patches and their metrics are the same in both modes. Throws when the
    // directory cannot back the scratch file: the engine's scratch refuses a
    // memory filesystem.
    LiveReportAccumulator(std::uint64_t ratio_interval, const std::string& scratch_directory,
                          BacktestEngine* released = nullptr);
    ~LiveReportAccumulator();
    LiveReportAccumulator(const LiveReportAccumulator&) = delete;
    LiveReportAccumulator& operator=(const LiveReportAccumulator&) = delete;

    report::LiveReportPatch update(const BacktestEngine& engine,
                                  std::uint64_t input_index, bool final_input = false);
    // Hand every row to the visitor, each array in report order with absolute
    // indices. Rows are borrowed during the callback. Publish only on successful
    // return; offsets and logical lengths stay in the returned patch, no rows.
    // A host that presents a bounded tail gets the closed trades before the last
    // one in groups, each without an equity point, and then the rest with it.
    report::LiveReportPatch visit_update(const BacktestEngine& engine,
        std::uint64_t input_index, const report::LiveReportVisitor& visitor,
        bool final_input = false);
    const report::LiveReportWork& work() const noexcept;
    std::uint64_t ratios_as_of_input() const noexcept;
    // The next read, of `input_index`, presents these ratios and computes none.
    // They stand as the last read left them; a replay writes in what the
    // committed report of that input changed.
    pf_equity_stats_t& committed_ratios(std::uint64_t input_index) noexcept;

    // For a run that is saved: where this reader stands, and the points that it has
    // taken out of the engine, oldest first.
    LiveReportPlace place() const noexcept;
    std::size_t released_points() const noexcept;
    void visit_released(const std::function<void(const pf_equity_point_t&)>& visit) const;
    // For the new reader of a run that was loaded, ahead of its first read. That read is
    // the one of `place.cursor` again: it hands over the whole report as it stood there.
    void go_on_from(const LiveReportPlace& place) noexcept;

private:
    friend class NativeExecutionConsumer;
    struct State;
    std::unique_ptr<State> state_;
};

// A native stream whose spec declares NativeEventRetention::Full, as the v1 C
// configuration does, keeps every driver point and account row for the life
// of the stream: a record that grows with each input. A caller that reads no
// event of its stream after the fact asks here to keep only `retention` of it
// from the stream's next begin on: Window (the unread window, flat in the
// input count), Commands (the whole command journal and every account row) or
// Full (the whole record, as 1.13.0 kept it, growing with each input). It is the
// kernel's readback switch (set_retention_override): the spec, its digest,
// every decision and every hash stay the spec's. What changes is what
// native_events() can still return, and native_events_dropped() counts every
// event a narrower retention let go unread. `engine` is a configured native
// host, not yet begun.
void keep_live_event_window(BacktestEngine& engine,
                            NativeEventRetention retention = NativeEventRetention::Window);

}

namespace save {

// Saves the run together with the reader of its live report (pineforge/save/run.hpp):
// the points that the reader has taken out of the run, and a part of its own that says
// where it stands.
void save_run(const BacktestEngine& run, FileWriter& file, const LiveReportAccumulator& reader);

// Reads that part, behind load_run. The run that was loaded gets a new reader:
//
//     save::load_run(run, history, n, input_tf, script_tf, file);
//     const auto place = save::load_reader(file);
//     file.done();
//     LiveReportAccumulator reader(...);
//     reader.go_on_from(place);
//     reader.update(run, place.cursor); // the whole report as it stood at the save
LiveReportPlace load_reader(FileReader& file);

}
}
