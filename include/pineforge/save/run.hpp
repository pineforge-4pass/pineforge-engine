#pragma once
// For the engine's own use: these names can change with any version. The file has a
// version of its own, and a file of another build is refused.
//
// A live run, saved whole and loaded whole: it goes on with its next input as if
// it had never stopped.
//
// Saving, between two inputs of the run:
//
//     save::FileWriter file({build, settings, inputs, run.stream_state_hash()});
//     save::save_run(run, file);
//     const std::string bytes = file.finish();
//
// The state of a long run can be larger than the memory that the run may use. Then the
// writer is handed a function that writes the bytes to a disk as they come, and the
// reader one that reads them back (file.hpp).
//
// Loading, into a new strategy of the same build that was given the same
// settings. The call stands in the place of `run.stream_begin(...)` and is handed
// the same history:
//
//     save::FileReader file(bytes);
//     file.require(build, settings);
//     save::load_run(run, history, n, input_tf, script_tf, file);
//     file.done();
//
// All of them throw `Refused` with the reason, in words for the user. A run whose
// save is refused stays as it is and goes on. A run whose load is refused is of no
// use: make a new strategy and begin it with the whole history.
//
// The saved bytes follow from the state of the run alone. Two runs of one build in
// the same state save the same bytes, whether one of them was loaded or not.
//
// After a load `run.stream_state_hash()` has to be the number in the head of the
// file. The caller compares the two before the run takes an input.
//
// A run whose live report is read by a LiveReportAccumulator is saved together with
// this reader: see save_run and load_reader in src/live_report.hpp.
#include <pineforge/save/file.hpp>

#include <functional>
#include <string>

namespace pineforge {

struct Bar;
inline namespace engine_script_run_v23 { class BacktestEngine; }

namespace save {

// Adds all that the run goes on with to the file. Whoever has taken the first points
// of the curve out of the run writes them here, their number first.
void save_run(const BacktestEngine& run, FileWriter& file,
              const std::function<void(Writer&)>& first_points = {});

// Begins the run where the saved one stood. Bars that were in the history of the
// saved run are not played again. The run has all points of its curve again.
void load_run(BacktestEngine& run, const Bar* history, int n, const std::string& input_tf,
              const std::string& script_tf, FileReader& file);

} // namespace save
} // namespace pineforge
