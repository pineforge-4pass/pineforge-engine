// A run of the engine that writes a result file: what the two setters take,
// and the same rows, counts and summary as with the lines.
#include "report_sink_failure_fixture.hpp"
#include "result_file_fixture.hpp"

#include <pineforge/native_host.hpp>
#include <pineforge/pineforge.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string>
#include <unistd.h>
#include <vector>

namespace {
using namespace pineforge;
using cr150_w1::Directory;
using cr150_w1::require;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t minute = 60000;
constexpr int bars = 5000;

// Every kind of row, some with missing values, and trades all the way.
class Host final : public NativeStrategyHost {
public:
    int stop_at = -1;

    Host() {
        declare_outputs(3, 2, 3);
        require(set_outputs_enabled(true), "turn the outputs on");
        set_trace_enabled(true);
        set_broker_state_hash_recording(true);
    }
    void configure(std::uint64_t number) {
        NativeRunSpec spec;
        spec.identity = {"result file", number};
        spec.input_tf = spec.script_tf = "1";
        spec.tickerid = "TEST:RESULT";
        spec.timezone = "UTC";
        spec.session = "24x7";
        spec.initial_capital = 10000.0;
        spec.point_value = spec.account_fx = 1.0;
        spec.price_tick = 0.01;
        spec.report_policy = NativeReportPolicy::KernelRecorded;
        spec.report_open_position_at_end = true;
        require(configure_native(spec).status == NativeSetupStatus::Applied, "configure the run");
    }
    pf_strategy_t handle() { return static_cast<pf_strategy_t>(static_cast<BacktestEngine*>(this)); }

    void on_native_run_begin() override {
        bar_ = 0;
        average_ = 100.0;
        output_run_begin();
        output_constant(0, 70.0);
        output_constant(1, -0.0);
        // The third constant stays without a value.
    }
    void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
        const int i = bar_++;
        if (i == stop_at) throw std::runtime_error("the script stops here");
        const auto open = context.script_bar_open_ms;
        output_bar(open, i % 9 == 8 ? INT64_MIN : open + minute);
        output_value(0, bar.close);
        average_ += (bar.close - average_) / 14.0;
        output_value(1, i < 13 ? none : average_);
        if (i % 2) output_value(2, -0.0);
        if (i % 3 == 0) output_event(0, bar.close);
        if (i % 5 == 0) output_event(1, none, i % 2 ? std::string("crossed \"up\"\n") : std::string("a\0b\xff", 4));
        trace("close", bar.close);
        if (i % 4 == 0) trace("nothing \xc3\xa9", none);
        if (i % 7 == 0 || i % 7 == 4) {
            native_order::Request order;
            order.intent = native_order::Transact{i % 7 == 0 ? 1.0 : -1.0};
            order.label = i % 7 == 0 ? "buy " + std::to_string(i) : "sell";
            submit(order);
        }
    }

private:
    int bar_ = 0;
    double average_ = 100.0;
};

std::vector<Bar> feed() {
    std::vector<Bar> all;
    for (int i = 0; i < bars; ++i) {
        const double price = 100.0 + (i * 37 % 101) * 0.25;
        all.push_back({price, price + 0.5, price - 0.5, price + 0.125, 1.0, INT64_C(1704067200000) + i * minute});
    }
    return all;
}

std::string bytes_of(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

struct Outcome {
    pf_report_sink_receipt_v1 receipt{};
    pf_report_sink_summary_v1 summary{};
    pf_report_sink_diagnostics_v1 diagnostics{};
    int trades = 0;
};

Outcome run(Host& host, std::uint64_t number = 1, int count = bars) {
    host.configure(number);
    const auto input = feed();
    host.run(input.data(), count);
    ReportC report{};
    host.fill_report(&report);
    Outcome outcome;
    outcome.receipt.struct_size = sizeof outcome.receipt;
    outcome.summary.struct_size = sizeof outcome.summary;
    outcome.diagnostics.struct_size = sizeof outcome.diagnostics;
    outcome.receipt.version = outcome.summary.version = outcome.diagnostics.version = 1;
    require(strategy_report_sink_receipt_v1(host.handle(), &outcome.receipt) == 0
                && strategy_report_sink_summary_v1(host.handle(), &outcome.summary) == 0
                && strategy_report_sink_diagnostics_v1(host.handle(), &outcome.diagnostics) == 0,
            "read the receipt, the summary and the diagnostics");
    outcome.trades = report.total_trades;
    BacktestEngine::free_report(&report);
    return outcome;
}

constexpr const char* origin = R"({"codegen":{"version":"1"},"feed":{}})";

pf_report_sink_blocks_v1 to_path(const std::string& path) {
    return {{sizeof(pf_report_sink_blocks_v1), 2, path.c_str(), "a run", nullptr}, origin, 1, 0};
}

// The same rows as the lines, in a file and in a stream, in every run of the handle.
void same_run() {
    Directory directory;
    const auto text = directory.file("lines"), path = directory.file("blocks");
    Host with_lines, with_blocks;
    const pf_report_sink_v1 lines{sizeof lines, 1, text.c_str(), "a run", nullptr};
    require(strategy_set_report_sink_v1(with_lines.handle(), &lines) == 0, "install the lines");
    {
        const auto blocks = to_path(path);
        require(strategy_set_report_sink_v1(with_blocks.handle(), &blocks.sink) == 0, "install the blocks");
    }
    for (const std::uint64_t number : {1, 2}) {
        const auto want = run(with_lines, number), got = run(with_blocks, number);
        require(want.receipt.complete && got.receipt.complete && want.trades > 700 && want.trades == got.trades,
                "a run failed: " + with_blocks.last_error());
        const auto file = result_file::read(bytes_of(path));
        result_file::need_same_rows(bytes_of(text), file);
        require(want.receipt.reserved[0] == 0, "the receipt of the lines says something new");
        auto receipt = want.receipt;
        std::memcpy(receipt.sha256_hex, file.sum.c_str(), file.sum.size() + 1);
        receipt.reserved[0] = PF_REPORT_SINK_HAS_OUTPUTS | PF_REPORT_SINK_HAS_TRACE | PF_REPORT_SINK_HAS_HASHES;
        require(std::memcmp(&receipt, &got.receipt, sizeof receipt) == 0, "another receipt");
        require(std::memcmp(&want.summary, &got.summary, sizeof want.summary) == 0, "another summary");
        require(std::memcmp(&want.diagnostics, &got.diagnostics, sizeof want.diagnostics) == 0, "other diagnostics");
        const std::string start = R"({"schema":"pineforge-result","version":1,"run_id":"a run",)";
        const auto ending = std::string(R"(,"origin":)") + origin + "}";
        require(file.more == 1 && file.head.compare(0, start.size(), start) == 0
                    && file.head.size() > ending.size()
                    && file.head.compare(file.head.size() - ending.size(), ending.size(), ending) == 0,
                "the name, the origin or the mark is lost: " + file.head);
    }

    // Few bars: a pipe takes them without a reader.
    Host with_stream;
    int ends[2];
    require(::pipe(ends) == 0, "make a pipe");
    cr150_w1::Fd reader(ends[0]), writer(ends[1]);
    {
        const pf_report_sink_fd_blocks_v1 blocks{{sizeof blocks, 2, writer.value, "a run"}, origin, 1, 0};
        require(strategy_set_report_sink_fd_v1(with_stream.handle(), &blocks.sink) == 0, "install the stream");
    }
    require(run(with_stream, 3, 100).receipt.complete && run(with_blocks, 3, 100).receipt.complete, "a short run");
    writer.reset();
    std::string got;
    char part[4096];
    for (ssize_t count; (count = ::read(reader.value, part, sizeof part)) > 0;)
        got.append(part, static_cast<std::size_t>(count));
    require(got == bytes_of(path), "a stream gets other bytes than a file");
}

void failed_run() {
    Directory directory;
    const auto path = directory.file("failed");
    Host host;
    host.stop_at = 4500;
    const auto blocks = to_path(path);
    require(strategy_set_report_sink_v1(host.handle(), &blocks.sink) == 0, "install the blocks");
    const auto outcome = run(host);
    require(!host.last_error().empty() && !outcome.receipt.complete && outcome.receipt.sha256_hex[0] == '\0'
                && !outcome.summary.complete && !outcome.diagnostics.complete, "a failed run has a receipt");
    const auto bytes = bytes_of(path);
    require(bytes.compare(0, 8, "PFRESULT") == 0 && bytes.find(std::string("end\0\0\0\0\0", 8)) == std::string::npos,
            "a failed run has an end");
}

// What each setter takes, and what a library without the blocks would take of it.
void descriptors() {
    Host host;
    Directory directory;
    const auto path = directory.file("never written");
    cr150_w1::Socket socket;
    const auto both = [&](const char* what, int expected, const auto& change) {
        auto file = to_path(path);
        pf_report_sink_fd_blocks_v1 stream{{sizeof stream, 2, socket.writer.value, nullptr}, origin, 1, 0};
        change(file);
        change(stream);
        require(strategy_set_report_sink_v1(host.handle(), &file.sink) == expected, std::string("a path: ") + what);
        require(strategy_set_report_sink_fd_v1(host.handle(), &stream.sink) == expected, std::string("a stream: ") + what);
    };
    const std::string longest = R"({"a":")" + std::string(64 * 1024 - 8, 'x') + R"("})", longer = longest + " ";
    both("as it is", 0, [](auto&) {});
    both("no part behind the rows", 0, [](auto& blocks) { blocks.more = 0; });
    both("no origin", 0, [](auto& blocks) { blocks.origin = nullptr; });
    both("an origin of 64 KiB", 0, [&](auto& blocks) { blocks.origin = longest.c_str(); });
    both("a longer origin", -1, [&](auto& blocks) { blocks.origin = longer.c_str(); });
    both("an empty origin", -1, [](auto& blocks) { blocks.origin = ""; });
    both("another mark", -1, [](auto& blocks) { blocks.more = 2; });
    both("a reserved word", -1, [](auto& blocks) { blocks.reserved = 1; });
    both("the size of the lines", -1, [](auto& blocks) { blocks.sink.struct_size = sizeof blocks.sink; });
    both("a later size", -1, [](auto& blocks) { blocks.sink.struct_size += 8; });
    both("the version of the lines", -1, [](auto& blocks) { blocks.sink.version = 1; });
    both("a later version", -1, [](auto& blocks) { blocks.sink.version = 3; });
    both("the lines", 0, [](auto& blocks) { blocks.sink.version = 1; blocks.sink.struct_size = sizeof blocks.sink; });
    auto file = to_path(path);
    file.sink.path = "";
    const pf_report_sink_fd_blocks_v1 stream{{sizeof stream, 2, -1, nullptr}, nullptr, 0, 0};
    require(strategy_set_report_sink_v1(host.handle(), &file.sink) == -1
                && strategy_set_report_sink_fd_v1(host.handle(), &stream.sink) == -1, "nothing to write to");
    require(strategy_set_report_sink_v1(host.handle(), nullptr) == 0 && ::access(path.c_str(), F_OK) != 0,
            "a setter wrote, or the sink cannot be removed");
}
} // namespace

int main() {
    const struct { const char* name; void (*run)(); } cases[] = {
        {"same run", same_run}, {"failed run", failed_run}, {"descriptors", descriptors}};
    int failed = 0;
    for (const auto& [name, run] : cases) {
        try {
            run();
        } catch (const std::exception& error) {
            ++failed;
            std::fprintf(stderr, "%s: %s\n", name, error.what());
        }
    }
    if (!failed) std::printf("report sink blocks in a run: %zu cases passed\n", std::size(cases));
    return failed ? 1 : 0;
}
