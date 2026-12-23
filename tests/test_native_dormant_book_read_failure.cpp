// Truncating real spill files must preserve the failure code, text, and callback
// position through continuation hashing, broker hashing, and commands.
// Reuse descriptor truncation from the spilled hash tests; reads always reach
// the backing file rather than returning synthetic success.
// A print cannot observe faults in orders that it does not read.
// These cases explicitly read damaged data and propagate the real failure
// through public run/stream calls or the carried-failure guard.
// A stream ended on a partial slot now runs the same report point at that last
// calculation as at a confirmed one; the partial-end rows pin this per policy.
// A digest that waits reads the rows when somebody asks, and at the latest
// before a batch returns; the waiting-digest rows pin that no digest comes out.
#include "book_spill_fixture.hpp"
#include <pineforge/native_host.hpp>
#include <pineforge/run_failure.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <stdexcept>
#include <string>
#include <vector>

#include <unistd.h>

namespace {
using namespace pineforge;
namespace no = pineforge::native_order;
constexpr std::size_t resident = 4096;

void require(bool value, const char* text) {
    if (!value) throw std::runtime_error(text);
}

enum class Mode { Continuation, Broker, Carried, Promotion };

class Host final : public NativeStrategyHost {
public:
    explicit Host(Mode mode) : mode_(mode) {}
    std::size_t input_bars = 0;
    std::size_t script_bars = 0;
    std::size_t tick_callbacks = 0;
    bool injected = false;
    bool answered = false;
    bool carried = false;
    std::vector<int> book_files;

    NativeExecutionConsumer& consumer() {
        return as_native_consumer(execution_consumer());
    }
    void on_native_input(const Bar&, const NativeInputContext&) override { ++input_bars; }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        ++script_bars;
        if (script_bars == 1) {
            for (std::size_t i = 0; i < resident; ++i) put(i);
        } else if (script_bars == 2) {
            book_files = book_spill_fixture::capture(*this, [&] { put(resident); });
            for (std::size_t i = resident + 1; i < resident + 512; ++i) put(i);
        } else if (script_bars == 3
                   && mode_ != Mode::Carried && mode_ != Mode::Promotion) {
            inject_and_read();
        }
    }
    void on_native_tick(const Bar&, const NativeTickContext&) override {
        ++tick_callbacks;
        if ((mode_ == Mode::Carried || mode_ == Mode::Promotion) && !injected)
            inject_and_read();
    }
private:
    void inject_and_read() {
        require(consumer().request_core().book_spilled(), "spill read fault book did not spill");
        require(!book_files.empty(), "spill read fault first spill opened no observable file");
        if (mode_ == Mode::Promotion) {
            // Prove the selected command must decode a spilled target before
            // cutting its file. A lookup reads once; promotion itself does not
            // increment this public lookup census.
            const auto reads = consumer().request_core().book_lookup_reads().rows;
            require(static_cast<bool>(consumer().request_core().hold_live(victim_)),
                    "spilled promotion target missing before read fault");
            require(consumer().request_core().book_lookup_reads().rows == reads + 1,
                    "promotion target was resident instead of spilled");
        }
        for (const int fd : book_files) {
            require(::ftruncate(fd, 0) == 0, "spill read fault could not truncate a book file");
            injected = true;
        }
        if (mode_ == Mode::Continuation) {
            (void)native_continuation_hash();
            answered = true;
        } else if (mode_ == Mode::Broker) {
            (void)broker_state_hash();
            answered = true;
        } else if (mode_ == Mode::Promotion) {
            // A real command must promote/decode its target, and must never
            // swallow this genuine read error.
            (void)cancel(victim_);
            answered = native_state().kind != NativeLifecycleKind::Failed;
        } else {
            // The noexcept kernel fold carries the REAL read failure.
            // on_native_tick precedes matching at this observed point:
            // unlike a script-bar callback, no report-point rethrow can
            // surface the carry before the matcher's carried-failure guard.
            (void)consumer().continuation_hash();
            try {
                consumer().request_core().rethrow_book_read_failure();
            } catch (const std::exception&) {
                carried = true;
            }
            require(carried, "noexcept continuation fold did not carry the failed spill read");
        }
    }
    void put(std::size_t i) {
        no::Request r{no::Transact{(i & 1) ? -1.0 : 1.0}, "rest", ""};
        r.trigger = no::Limit{(i & 1) ? 200.0 : 50.0};
        const auto result = submit(r);
        require(result.handle.has_value(), "spill read fault request placement refused");
        if (i + 1 == resident) victim_ = *result.handle;
    }
    Mode mode_;
    no::RequestHandle victim_{};
};

void run(Mode mode, const char* name) {
    Host h(mode);
    NativeRunSpec s;
    s.identity = {"c3-dormant-read-failure", 1};
    s.input_tf = "5"; s.script_tf = "5";
    s.tickerid = "TEST:DORMANT"; s.timezone = "UTC"; s.session = "24x7";
    s.slot_label_policy = NativeSlotLabelPolicy::FeedTolerant;
    s.initial_capital = 1.0e9; s.point_value = 1; s.account_fx = 1;
    // The carried row injects inside on_native_tick, immediately before
    // matching. HostRecorded still rethrows carries at a script report point.
    s.report_policy = NativeReportPolicy::HostRecorded;
    require(h.configure_native(s).status == NativeSetupStatus::Applied, "spill read fault run configuration refused");
    std::array<Bar, 5> bars{};
    for (std::size_t i = 0; i < bars.size(); ++i)
        bars[i] = {100, 100, 100, 100, 1,
                   1736121600000LL + static_cast<std::int64_t>(i) * 300000};
    if (mode == Mode::Carried || mode == Mode::Promotion) {
        require(h.stream_begin(bars.data(), 3, "5", "5"), "spill command or carried-failure stream warmup failed");
        require(!h.stream_push_tick({1736122500000LL, 1, 100, 1}),
                "command or carried spill read failure did not fail the observed matching point");
    } else {
        h.run(bars.data(), static_cast<int>(bars.size()));
    }
    require(h.injected && !h.answered, "spill read fault was absent or the damaged operation returned successfully");
    require(h.native_state().kind == NativeLifecycleKind::Failed, "spill read failure did not fail the run");
    const auto failure = run_failure_value_of(h);
    require(failure.code == RunFailureCode::scratch_io_failed, h.last_error().c_str());
    require(h.script_bars == 3, "spill read failure moved to a later script callback");
    if (mode == Mode::Carried || mode == Mode::Promotion) {
        require((mode == Mode::Promotion || h.carried)
                    && h.input_bars == 3 && h.tick_callbacks == 1,
                "command or carried spill read failure missed the first observed matching point");
    } else {
        require(h.input_bars == 3, "public hash spill read failure moved from the fault callback");
    }
    std::printf("%s input=%zu script=%zu ticks=%zu failure=%s native=%u operation=%u text=%s\n",
                name, h.input_bars, h.script_bars, h.tick_callbacks, run_failure_code_name(failure.code),
                static_cast<unsigned>(h.native_state().failure.code),
                static_cast<unsigned>(h.native_state().failure.operation), h.last_error().c_str());
}

enum class Damage { None, Truncate, TruncateCarried };

// The book spills as in Host. Three confirmed slots warm the stream up and one
// print opens a fourth, so the fourth calculation is the partial one that
// stream_end(true) finalizes; the spill files are damaged there, or not at all
// in the control rows.
class PartialEndHost final : public NativeStrategyHost {
public:
    explicit PartialEndHost(Damage damage) : damage_(damage) {}
    std::size_t script_bars = 0;
    std::size_t truncated = 0;
    bool spilled = false;
    bool carried = false;
    std::vector<int> book_files;

    NativeExecutionConsumer& consumer() {
        return as_native_consumer(execution_consumer());
    }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        ++script_bars;
        if (script_bars == 1) {
            for (std::size_t i = 0; i < resident; ++i) put(i);
        } else if (script_bars == 2) {
            book_files = book_spill_fixture::capture(*this, [&] { put(resident); });
            for (std::size_t i = resident + 1; i < resident + 512; ++i) put(i);
        } else if (script_bars == 4) {
            spilled = consumer().request_core().book_spilled();
            if (damage_ == Damage::None) return;
            for (const int fd : book_files)
                if (::ftruncate(fd, 0) == 0) ++truncated;
            if (damage_ == Damage::TruncateCarried) {
                // The noexcept kernel fold carries the REAL read failure;
                // this rethrow confirms the carry and leaves it pending.
                (void)consumer().continuation_hash();
                try {
                    consumer().request_core().rethrow_book_read_failure();
                } catch (const std::exception&) {
                    carried = true;
                }
            }
        }
    }
private:
    void put(std::size_t i) {
        no::Request r{no::Transact{(i & 1) ? -1.0 : 1.0}, "rest", ""};
        r.trigger = no::Limit{(i & 1) ? 200.0 : 50.0};
        const auto result = submit(r);
        require(result.handle.has_value(), "partial end request placement refused");
    }
    Damage damage_;
};

const char* policy_name(NativeReportPolicy policy) {
    switch (policy) {
    case NativeReportPolicy::HostRecorded: return "host-recorded";
    case NativeReportPolicy::KernelRecorded: return "kernel-recorded";
    case NativeReportPolicy::KernelRecordedAtHostMarks: return "kernel-recorded-at-host-marks";
    }
    return "unknown-policy";
}

const char* damage_name(Damage damage) {
    switch (damage) {
    case Damage::None: return "none";
    case Damage::Truncate: return "truncate";
    case Damage::TruncateCarried: return "truncate+carry";
    }
    return "unknown-damage";
}

// The partial end now runs the same report point as a confirmed calculation:
// the partial branch of finalize_observed_tick_slot records through
// record_script_report_point. There a book read failure that a noexcept fold
// has already carried fails the stream under every report policy, and under
// KernelRecorded the continuation hash also reads the spilled rows, so damaged
// files fail it there even when nothing was carried. HostRecorded folds the
// equity extremes there and KernelRecordedAtHostMarks folds nothing; neither
// reads a book row, so truncated files alone do not fail them. Rows:
//   KernelRecorded             none: completes; truncate, truncate+carry: fail
//   KernelRecordedAtHostMarks  none, truncate: complete; truncate+carry: fails
//   HostRecorded               none, truncate: complete; truncate+carry: fails
// Every failing row ends with stream_end(true) false, a Failed lifecycle and
// scratch_io_failed.
void run_partial_end(NativeReportPolicy policy, Damage damage) {
    PartialEndHost h(damage);
    NativeRunSpec s;
    s.identity = {"dormant-partial-end-read-failure", 1};
    s.input_tf = "5"; s.script_tf = "5";
    s.tickerid = "TEST:DORMANT"; s.timezone = "UTC"; s.session = "24x7";
    s.slot_label_policy = NativeSlotLabelPolicy::FeedTolerant;
    s.initial_capital = 1.0e9; s.point_value = 1; s.account_fx = 1;
    s.report_policy = policy;
    require(h.configure_native(s).status == NativeSetupStatus::Applied, "partial end run configuration refused");
    std::array<Bar, 3> bars{};
    for (std::size_t i = 0; i < bars.size(); ++i)
        bars[i] = {100, 100, 100, 100, 1,
                   1736121600000LL + static_cast<std::int64_t>(i) * 300000};
    require(h.stream_begin(bars.data(), static_cast<int>(bars.size()), "5", "5"),
            "partial end stream warmup failed");
    require(h.stream_push_tick({1736122500000LL + 1000, 1, 100, 1}),
            "partial end print opening the fourth slot failed");
    const bool ended = h.stream_end(true);
    const bool fails = damage == Damage::TruncateCarried
        || (damage == Damage::Truncate && policy == NativeReportPolicy::KernelRecorded);
    require(h.script_bars == 4, "partial end did not finalize exactly one partial calculation");
    require(h.spilled && !h.book_files.empty(), "partial end book did not spill to an observable file");
    if (damage != Damage::None)
        require(h.truncated == h.book_files.size(), "partial end could not truncate a book file");
    if (damage == Damage::TruncateCarried)
        require(h.carried, "noexcept continuation fold did not carry the failed spill read");
    const auto kind = h.native_state().kind;
    if (fails) {
        require(!ended, "partial end over an unreadable book returned success");
        require(kind == NativeLifecycleKind::Failed, "partial end over an unreadable book did not fail the stream");
        require(run_failure_value_of(h).code == RunFailureCode::scratch_io_failed,
                (std::string("partial end read failure has the wrong code: ") + h.last_error()).c_str());
        require(!h.last_error().empty(), "partial end read failure has no text");
    } else {
        require(ended && kind == NativeLifecycleKind::Completed,
                (std::string("partial end did not complete: ") + h.last_error()).c_str());
    }
    std::printf("partial-end %s %s stream_end=%d state=%s script=%zu failure=%s text=%s\n",
                policy_name(policy), damage_name(damage), ended ? 1 : 0,
                kind == NativeLifecycleKind::Failed ? "failed" : "completed", h.script_bars,
                fails ? run_failure_code_name(run_failure_value_of(h).code) : "none",
                h.last_error().c_str());
}

// The digest of a bar waits until somebody asks for it, and the spilled rows are read only then.
// In its first bars a batch still finds out how much room the resident rows of a bar take, and
// mixes each of them at once. The files are cut off long behind that. A run that records a digest
// a bar asks at once and ends there. One that asks later ends at that question, and one that never
// asks ends before it returns: with the same code and the same words, and never with a digest.
constexpr std::size_t cut_bar = 40, question_bar = 50, last_bar = 60;

class UnreadHost final : public NativeStrategyHost {
public:
    explicit UnreadHost(std::size_t asks) : asks_(asks) {}
    std::size_t script_bars = 0;
    bool cut = false;
    bool answered = false;

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        ++script_bars;
        if (script_bars == 1) {
            for (std::size_t i = 0; i < resident; ++i) put(i);
        } else if (script_bars == 2) {
            book_files_ = book_spill_fixture::capture(*this, [&] { put(resident); });
            for (std::size_t i = resident + 1; i < resident + 512; ++i) put(i);
        } else if (script_bars == cut_bar) {
            for (const int fd : book_files_) cut = ::ftruncate(fd, 0) == 0;
        }
        if (script_bars == asks_) {
            (void)broker_state_hash();
            answered = true;
        }
    }
private:
    void put(std::size_t i) {
        no::Request r{no::Transact{(i & 1) ? -1.0 : 1.0}, "rest", ""};
        r.trigger = no::Limit{(i & 1) ? 200.0 : 50.0};
        require(submit(r).handle.has_value(), "waiting digest request placement refused");
    }
    std::size_t asks_;
    std::vector<int> book_files_;
};

struct Ended {
    std::string text;
    std::size_t bars = 0;
    bool answers = false; // a question behind the run
};

Ended run_unread(bool records, std::size_t asks) {
    UnreadHost h(asks);
    h.set_broker_state_hash_recording(records);
    NativeRunSpec s;
    s.identity = {"dormant-waiting-digest", 1};
    s.input_tf = "5"; s.script_tf = "5";
    s.tickerid = "TEST:DORMANT"; s.timezone = "UTC"; s.session = "24x7";
    s.slot_label_policy = NativeSlotLabelPolicy::FeedTolerant;
    s.initial_capital = 1.0e9; s.point_value = 1; s.account_fx = 1;
    s.report_policy = NativeReportPolicy::KernelRecorded;
    require(h.configure_native(s).status == NativeSetupStatus::Applied, "waiting digest run configuration refused");
    std::array<Bar, last_bar> bars{};
    for (std::size_t i = 0; i < bars.size(); ++i)
        bars[i] = {100, 100, 100, 100, 1,
                   1736121600000LL + static_cast<std::int64_t>(i) * 300000};
    h.run(bars.data(), static_cast<int>(bars.size()));
    require(h.cut && !h.answered, "a digest came out of a book that can't be read back");
    require(h.native_state().kind == NativeLifecycleKind::Failed, "a run over an unread book did not fail");
    require(run_failure_value_of(h).code == RunFailureCode::scratch_io_failed, h.last_error().c_str());
    Ended ended{h.last_error(), h.script_bars};
    try {
        (void)h.broker_state_hash();
        ended.answers = true;
    } catch (const std::exception&) {}
    std::printf("waiting digest records=%d asks=%zu script=%zu text=%s\n", records ? 1 : 0, asks,
                h.script_bars, h.last_error().c_str());
    return ended;
}

void run_waiting_digest() {
    const auto at_once = run_unread(true, 0);
    const auto asked = run_unread(false, question_bar);
    const auto never_asked = run_unread(false, 0);
    require(at_once.bars == cut_bar, "a recorded digest did not read the damaged rows at its bar");
#ifdef NDEBUG
    // A build with assertions compares each kept point with the rows, so it meets the damage sooner.
    require(asked.bars == question_bar, "the question is not where the damaged rows were read");
    require(never_asked.bars == last_bar, "the damaged rows were read without a question");
#endif
    for (const auto& late : {asked, never_asked}) {
        require(late.text == at_once.text, "the failure has other words when the digest has waited");
        require(!late.answers, "a digest came out of rows that can't be read back");
    }
}
} // namespace

int main() {
    try {
        run(Mode::Continuation, "continuation");
        run(Mode::Broker, "broker");
        run(Mode::Carried, "carried");
        run(Mode::Promotion, "promotion");
        // A partial stream end over an unreadable book: the rule and the nine
        // expected rows are stated above run_partial_end.
        const std::array<NativeReportPolicy, 3> policies{NativeReportPolicy::KernelRecorded,
                                                         NativeReportPolicy::KernelRecordedAtHostMarks,
                                                         NativeReportPolicy::HostRecorded};
        const std::array<Damage, 3> damages{Damage::None, Damage::Truncate, Damage::TruncateCarried};
        for (const auto policy : policies)
            for (const auto damage : damages)
                run_partial_end(policy, damage);
        run_waiting_digest();
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "test_native_dormant_book_read_failure: %s\n", e.what());
        return 1;
    }
}
