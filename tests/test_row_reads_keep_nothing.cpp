#define PINEFORGE_TEST_ALLOCATION_BYTES
#include "global_allocation_replacement.hpp"
#include "native_current_fixture.hpp"
#include "../src/recorded_rows.hpp"
#include <pineforge/cache_policy.hpp>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <string>

namespace {
using namespace pineforge;
constexpr int count = 4096;
constexpr std::size_t budget = 4096;

std::string text(int i, char fill) {
    auto value = std::to_string(i);
    value.resize(200, fill);
    return value;
}

std::uint64_t message_hash(const std::string& message) {
    std::uint64_t hash = 14695981039346656037ULL;
    for (unsigned char byte : message) hash = (hash ^ byte) * 1099511628211ULL;
    return hash;
}

StreamOrderAction action(int i) {
    const auto sequence = static_cast<std::uint64_t>(i + 1);
    return {sequence, 1000 + i, i, i % 2 == 0, i % 4 < 2, i + 0.25, i + 0.5,
            text(i, 'a'), text(i, 'b'), sequence + count, static_cast<std::size_t>(i)};
}

struct Host final : NativeStrategyHost {
    Host() { declare_outputs(0, 2); }
    void on_native_run_begin() override { output_run_begin(); }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}

    void populate() {
        stream_order_actions_.prepare(count, cache_policy_for_run().output_cache_bytes,
                                      report_scratch_directory(), scratch_io_policy_for_run());
        for (int i = 0; i < count; ++i) {
            stream_order_actions_.push_back(action(i));
            // Two events per output on each bar exercise both indices and the ordinal.
            if (i % 4 == 0) output_bar(1000 + i, 1004 + i);
            output_event(i % 2, i + 0.75, text(i, 'c'));
        }
    }

    std::size_t action_bytes() const { return stream_order_actions_.resident_bytes(); }
};

template<class T>
bool expect(const char* field, const T& expected, const T& actual, int index = -1) {
    if (expected == actual) return true;
    std::cerr << "FAIL" << field;
    if (index >= 0) std::cerr << " at " << index;
    std::cerr << ": expected " << expected << ", actual " << actual << '\n';
    return false;
}

template<class Row>
bool spilled(const char* name, std::size_t resident) {
    constexpr auto full = count * sizeof(Row);
    if (resident <= budget && resident < full) return true;
    std::cerr << "FAIL" << name << ": expected <= " << budget
              << " resident bytes and < " << full << " for all rows, actual " << resident << '\n';
    return false;
}

bool read_actions(const Host& host) {
    for (int i = 0; i < count; ++i) {
        const auto& row = host.stream_order_action_at(i);
        const auto want = action(i);
        if (!expect("action sequence", want.sequence, row.sequence, i)
            || !expect("timestamp", want.timestamp_ms, row.timestamp_ms, i)
            || !expect("action bar", want.bar_index, row.bar_index, i)
            || !expect("entry", want.is_entry, row.is_entry, i)
            || !expect("side", want.is_long, row.is_long, i)
            || !expect("quantity", want.quantity, row.quantity, i)
            || !expect("price", want.price, row.price, i)
            || !expect("id", want.order_id, row.order_id, i)
            || !expect("comment", want.comment, row.comment, i)
            || !expect("incarnation", want.entry_incarnation, row.entry_incarnation, i)
            || !expect("trade", want.closed_trade_index, row.closed_trade_index, i)) return false;
    }
    return true;
}

bool read_events(const Host& host) {
    for (int i = 0; i < count; ++i) {
        const auto row = host.output_event_at(i);
        const auto message = text(i, 'c');
        const std::int64_t open = 1000 + 4 * (i / 4);
        if (!expect("event present", true, static_cast<bool>(row), i)
            || !expect("event sequence", std::uint64_t(i + 1), row->sequence, i)
            || !expect("output", i % 2, row->output_index, i)
            || !expect("event bar", i / 4, row->bar_index, i)
            || !expect("open", open, row->bar_open_ms, i)
            || !expect("end", open + 4, row->bar_close_ms, i)
            || !expect("ordinal", std::uint32_t(i % 4 / 2), row->ordinal_in_bar, i)
            || !expect("phase", std::uint32_t(NativeRunPhase::Realtime), row->phase, i)
            || !expect("confirmed", 1u, row->confirmed, i)
            || !expect("value", i + 0.75, row->value, i)
            || !expect("has message", true, row->has_message, i)
            || !expect("message", message, row->message, i)
            || !expect("message hash", message_hash(message), row->message_hash64, i)) return false;
    }
    return true;
}

std::ptrdiff_t live_bytes() {
    return static_cast<std::ptrdiff_t>(global_allocation::live_bytes);
}
} // namespace

int main() try {
    global_allocation::recording = true;
    Host host;
    CacheDefaults policy;
    policy.output_cache_bytes = budget;
    host.set_cache_policy(policy);
    const Bar warmup{1, 1, 1, 1, 1, r4_test::T};
    if (!expect("configure", true, host.configure_native(r4_test::spec()).status == NativeSetupStatus::Applied)
        || !expect("outputs enabled", true, host.set_outputs_enabled(true))
        || !expect("stream begin", true, host.stream_begin(&warmup, 1, "1", "1"))
        || !expect("output cache bytes", budget, host.cache_policy_for_run().output_cache_bytes)) return 1;
    host.populate();
    if (!expect("stream end", true, host.stream_end())
        || !expect("action count", count, host.stream_order_actions_len())
        || !expect("event count", count, host.output_events_len())
        || !spilled<detail::ActionRow>("actions", host.action_bytes())
        || !spilled<detail::OutputEventRow>("events", host.output_event_resident_bytes())) return 1;

    // Keep both stores alive but let each caller's row die before sampling.
    const auto before = live_bytes();
    if (!read_actions(host)) return 1;
    const auto between = live_bytes();
    if (!read_events(host)) return 1;
    const auto after = live_bytes();
    if (between != before || after != between) {
        std::cerr << "FAIL retained heap bytes: actions " << between - before
                  << ", events " << after - between << ", expected 0 each\n";
        return 1;
    }
    return 0;
} catch (const std::exception& error) {
    std::cerr << "FAILexpected two complete walks, actual exception: " << error.what() << '\n';
    return 1;
}
