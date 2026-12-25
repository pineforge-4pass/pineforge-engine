// SPDX-License-Identifier: Apache-2.0
#include "saved_run.hpp"
#include "report_spool.hpp"
#include "transport.hpp"

#include <pineforge/bar.hpp>
#include <pineforge/detail/waiting_pages.hpp>
#include <pineforge/save/run.hpp>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstring>
#include <exception>
#include <fcntl.h>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <unistd.h>

namespace pineforge::save {

PF_SAVED(pf_bar_t, open, high, low, close, volume, timestamp);
PF_SAVED(live::Cursor, tick_seq, seen_tick, bar_timestamp, chart_bar, quiet_until);
PF_SAVED_NOT(live::Cursor, recorded_hash, "empty where a run is saved: no input is being replayed");
PF_SAVED(live::OrderEventTracker, event_cursor_);

} // namespace pineforge::save

namespace pineforge::live {
namespace {

using Clock = std::chrono::steady_clock;

// What a start needs for an input besides its calculation: it reads it from the ledger and
// compares its state number, its orders and its report. That took 0.6 ms where it was measured.
constexpr std::chrono::microseconds kComparing{500};
// The run saves itself when a start would need so many times as long for the inputs behind the
// state as the last save took. A crash is rare, and the writing goes on every day.
constexpr int kTimesASave = 10;

class CheckSum final : public ReportByteSink {
public:
    void write(std::string_view bytes) override { digest_.update(bytes); }
    std::string text() { return digest_.hex(); }

private:
    Sha256 digest_;
};

std::string check_sum(const ReportPayloadSource& report) {
    CheckSum sum;
    report(sum);
    return sum.text();
}

void notice(const std::string& text) {
    std::cerr << "pineforge-live: notice: " + text + '\n';
}

// A state on the disk. It goes there and comes back in pieces, so that a run with a memory
// limit has room for it. The two steps give back why they failed, or nothing.
class StateFile {
public:
    StateFile(const std::string& path, const char* step, int how)
        : failure_(std::string("cannot ") + step + ' ' + path + ": "),
          file_(::open(path.c_str(), how | O_CLOEXEC, 0600)) {
        check(file_ >= 0);
    }
    ~StateFile() {
        if (file_ >= 0) ::close(file_);
    }
    StateFile(const StateFile&) = delete;
    StateFile& operator=(const StateFile&) = delete;

    std::string write(std::uint64_t at, std::string_view bytes) const {
        // The system would end the process at a write past this size.
        if (at + bytes.size() > report_spool_write_limit()) return failed(EFBIG);
        while (!bytes.empty()) {
            const auto done = ::pwrite(file_, bytes.data(), bytes.size(), static_cast<off_t>(at));
            if (done < 0 && errno == EINTR) continue;
            if (done <= 0) return failed(done ? errno : EIO);
            if (const int lost = pineforge::detail::pages_written(file_, static_cast<std::uint64_t>(done)))
                return failed(lost);
            at += static_cast<std::uint64_t>(done);
            bytes.remove_prefix(static_cast<std::size_t>(done));
        }
        return {};
    }
    std::string read(std::uint64_t at, char* to, std::size_t count) const {
        while (count) {
            const auto done = ::pread(file_, to, count, static_cast<off_t>(at));
            if (done < 0 && errno == EINTR) continue;
            if (done <= 0) return failed(done ? errno : EIO);
            at += static_cast<std::uint64_t>(done);
            to += done;
            count -= static_cast<std::size_t>(done);
        }
        return {};
    }
    std::uint64_t size() const {
        const auto end = ::lseek(file_, 0, SEEK_END);
        check(end >= 0);
        return static_cast<std::uint64_t>(end);
    }
    // Takes the place of `path` once all of it is on the disk.
    void replace(const std::string& fresh, const std::string& path) const {
        check(::fsync(file_) == 0);
        check(::rename(fresh.c_str(), path.c_str()) == 0);
    }

private:
    std::string failed(int error) const { return failure_ + std::strerror(error); }
    void check(bool good) const {
        if (!good) throw std::runtime_error(failed(errno));
    }

    const std::string failure_;
    const int file_;
};

} // namespace

bool SavedRun::load(const LiveState& run, const std::vector<pf_bar_t>& history,
                    const std::string& input_tf, const std::string& script_tf) {
    std::error_code none;
    if (turned_down_ || !run.engine || !std::filesystem::exists(path_, none)) return false;
    on_trial = true;
    const StateFile state(path_, "read", O_RDONLY);
    save::FileReader file(state.size(), [&state](std::uint64_t at, char* to, std::size_t count) {
        return state.read(at, to, count);
    });
    file.require(run.build, run.settings);
    // The two types of a bar have one layout, as the C interface of the engine checks.
    save::load_run(*run.engine, reinterpret_cast<const Bar*>(history.data()),
                   static_cast<int>(history.size()), input_tf, script_tf, file);
    reader_place_ = save::load_reader(file);
    file.part("runner", [&](save::Reader& in) {
        save::read(in, run.cursor);
        save::read(in, run.order_events);
        save::read(in, report_);
    });
    file.done();
    number_ = file.head().number;
    if (run.number() != number_)
        throw std::runtime_error("the loaded run has another state number than the saved one");
    inputs_ = file.head().inputs;
    on_trial = false;
    return loaded_ = true;
}

void SavedRun::begin_replay() {
    on_trial = loaded_;
    if (turned_down_) notice("the saved state is not used, and every input is played again: " + *turned_down_);
}

void SavedRun::compare(const std::optional<RecordedInput>& last, const ReportPayloadSource& report) const {
    if (*inputs_ && (!last || last->state_hash != std::to_string(number_)))
        throw std::runtime_error("the ledger does not hold this state behind input " + std::to_string(*inputs_));
    if (check_sum(report) != report_)
        throw std::runtime_error("the loaded run gives another report than the saved one");
}

void SavedRun::go_on(const LiveState& run, std::uint64_t recorded) {
    on_trial = false;
    if (run.engine) bars_ = run.engine->script_bars_processed();
    if (loaded_)
        notice("loaded the state saved behind input " + std::to_string(*inputs_) + " and played " +
               std::to_string(recorded - *inputs_) + " recorded inputs after it");
}

bool SavedRun::turn_down(const std::string& reason) {
    if (!on_trial) return false;
    on_trial = loaded_ = false;
    inputs_.reset();
    turned_down_ = reason;
    return true;
}

void SavedRun::behind_input(const LiveState& run, std::uint64_t inputs, const ReportPayloadSource& report,
                            Clock::duration calculation) {
    const auto before = bars_;
    if (run.engine) bars_ = run.engine->script_bars_processed();
    work_ += calculation + kComparing;
    if ((run.engine && bars_ == before) || work_ < kTimesASave * cost_ || Clock::now() < next_) return;
    save_now(run, inputs, report);
}

void SavedRun::save_now(const LiveState& run, std::uint64_t inputs, const ReportPayloadSource& report) {
    if (inputs_ == inputs) return;
    const auto begin = Clock::now();
    // The old file stays good until the new one is whole. Only one run owns the ledger, so the
    // new file has one name, and a run that dies here leaves no more than this one behind.
    const std::string fresh = path_ + ".new";
    try {
        if (!run.engine) throw std::runtime_error("its library does not say which engine it was built with");
        const StateFile state(fresh, "write", O_WRONLY | O_CREAT | O_TRUNC);
        save::FileWriter file({run.build, run.settings, inputs, run.number()},
                              [&state](std::uint64_t at, std::string_view bytes) { return state.write(at, bytes); });
        save::save_run(*run.engine, file, *run.reader);
        file.part("runner", [&](save::Writer& out) {
            save::write(out, run.cursor);
            save::write(out, run.order_events);
            save::write(out, check_sum(report));
        });
        file.finish();
        state.replace(fresh, path_);
    } catch (const std::exception& error) {
        ::unlink(fresh.c_str());
        const Clock::duration took = Clock::now() - begin;
        cost_ = std::max(cost_, took);
        work_ = {};
        next_ = begin + took + std::max<Clock::duration>(std::chrono::minutes(1), 100 * took);
        const std::string reason = error.what();
        if (told_.insert(reason).second)
            notice("the state of this run is not saved, so its next start takes longer: " + reason);
        return;
    }
    inputs_ = inputs;
    const auto end = Clock::now();
    cost_ = end - begin;
    work_ = {};
    next_ = end + 100 * cost_;
}

} // namespace pineforge::live
