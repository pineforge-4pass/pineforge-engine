// SPDX-License-Identifier: Apache-2.0
#pragma once
// The state of a live run, kept beside its ledger in <ledger>.state. The next start loads
// it and plays only the inputs behind it.
//
// The ledger stays the record of the run. A state counts only where the ledger holds the
// same state number at the same input. Where a state is missing, old or damaged, the run
// plays every input again.
#include "order_events.hpp"
#include "store.hpp"
#include "../src/live_report.hpp"
#include "../src/native_calendar_memo.hpp"

#include <pineforge/pineforge.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace pineforge::live {

// Where the feed stands.
struct Cursor {
    std::uint64_t tick_seq = 0;
    bool seen_tick = false;
    std::int64_t bar_timestamp = -1;
    // The last `time` event: nothing traded before it, so no bar is missing there.
    std::int64_t quiet_until = native_calendar::kNothingSaid;
    // Whether this market can trade at 0 or below. The start of the run works it out (take_history), and no price of
    // the feed changes it.
    bool at_zero = false;
    // Where it can't, a bar or a trade with such a price is time without a trade: some feeds write a quiet time as
    // noughts or as -1. 1.16.0 refused these prices. 2.0.0 took them, so stops filled at 0 and the orders went out.
    // How many there were, and the times of the first and the last.
    std::uint64_t zeros = 0;
    std::int64_t first_zero = 0, last_zero = 0;

    // Whether a bar or a trade with this lowest price is such a one. Then it is counted, too.
    bool no_trade(std::int64_t at, double lowest) {
        if (at_zero || lowest > 0) return false;
        if (!zeros++) first_zero = at;
        last_zero = at;
        return true;
    }
};

// What a state is taken from and put back into.
struct LiveState {
    BacktestEngine* engine;                // null when the library does not say how it was built
    std::string build, settings;           // the check sum of the library, and the deployment
    std::function<std::uint64_t()> number; // the state number, as the ledger has it
    Cursor& cursor;
    OrderEventTracker& order_events;
    const LiveReportAccumulator* reader = nullptr; // of the live report, set before the first save
};

class SavedRun {
public:
    explicit SavedRun(std::string path) : path_(std::move(path)) {}

    // Begins the run where the saved one stood. False when no state is there: then the
    // caller begins it as ever. Throws when the state is no good.
    bool load(const LiveState& run, const std::vector<pf_bar_t>& history,
              const std::string& input_tf, const std::string& script_tf);
    bool loaded() const noexcept { return loaded_; }
    // How many inputs the loaded run had taken, 0 for one that was not loaded.
    std::uint64_t inputs() const noexcept { return loaded_ ? *inputs_ : 0; }
    // Where the new reader of a loaded run goes on.
    const LiveReportPlace& reader_place() const noexcept { return reader_place_; }
    // The ledger has taken the run. Now it can be said that a state was turned down and why:
    // a ledger that refuses the run gives its own reason, and nothing is played again.
    void begin_replay();
    // The loaded run has to stand where the ledger has it behind its last input, if it had
    // taken one, and to give the report that it had when it was saved. Throws when it does not.
    void compare(const std::optional<RecordedInput>& last, const ReportPayloadSource& report) const;
    // The inputs behind the state have been played and compared, too.
    void go_on(const LiveState& run, std::uint64_t recorded);

    // While this is set, a failure is the fault of the loaded state. turn_down() then answers
    // true, and the run starts over without the state.
    bool on_trial = false;
    bool turn_down(const std::string& reason);

    // Saves the run, if the state on the disk isn't this one. A run that can't be saved says
    // why, each reason once, and keeps the last state. What stood in the way can be gone later,
    // such as a full disk, so it tries again when the next save is due, a minute from now at the
    // earliest. The first try comes before the first new input, so that nobody learns it hours
    // later.
    void save_now(const LiveState& run, std::uint64_t inputs, const ReportPayloadSource& report);
    // Saves the run when this input completed a bar of the script. A save is left out until a
    // start would need ten times as long for the inputs since the last one as that save took.
    // Otherwise a long run would write its whole state at every bar, to spare its next start a
    // moment. It is also left out while the last one took more than one hundredth of the time
    // since then. `calculation`: how long the script took for this input. The four ratios of the
    // report are no part of it: a start reads them from the ledger.
    void behind_input(const LiveState& run, std::uint64_t inputs, const ReportPayloadSource& report,
                      std::chrono::steady_clock::duration calculation);

private:
    std::string path_;
    std::optional<std::uint64_t> inputs_; // in the state on the disk, once this run knows it
    std::uint64_t number_ = 0;
    std::string report_; // the check sum of the whole report
    LiveReportPlace reader_place_;
    std::optional<std::string> turned_down_; // why the state is no good
    bool loaded_ = false;
    std::set<std::string> told_; // why the run could not be saved
    std::int64_t bars_ = 0; // of the script, behind the last input
    std::chrono::steady_clock::duration cost_{}, work_{}; // of the last save, and for the inputs since
    std::chrono::steady_clock::time_point next_{};
};

} // namespace pineforge::live
