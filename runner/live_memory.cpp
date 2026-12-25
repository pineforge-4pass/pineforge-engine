// SPDX-License-Identifier: Apache-2.0
#include "live_memory.hpp"
#include "json.hpp"
#include "native_startup.hpp"
#include "out_of_memory.hpp"

#include <pineforge/detail/live_memory.hpp>
#include <pineforge/pineforge.h>

#include <curl/curl.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <pthread.h>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <unistd.h>

namespace pineforge::live {
namespace {
using runner::kib;
using runner::mib;
using runner::sum;

// Every later thread: its stack, and the small freed blocks that the allocator
// keeps for it. A TLS handshake, a name lookup and SQLite need a part of it.
constexpr std::uint64_t thread_stack = 512 * kib, thread_blocks = 256 * kib;

// The report: two documents, the one that goes on and the one that a
// checkpoint reads back from the ledger. Each has seven lists with two files,
// and a file a buffer of 64 KiB, which can have twice the room. The rest is
// for the rows on their way there, and for the saved state, which goes to its
// file in blocks of 64 KiB.
constexpr std::uint64_t report_room = 2 * 7 * 2 * 128 * kib + 2 * mib;

// SQLite: two connections with 2 MB of pages each and their statements. Then
// the lists that go with the largest value of a row, 2 GiB in pages of 4 KiB:
// its pages, and the frames of its transaction. The index of the frames is a
// shared mapping, which the system does not count as data.
constexpr std::uint64_t value_pages = 2048 * mib / (4 * kib);
constexpr std::uint64_t frame_index = value_pages * 8;
constexpr std::uint64_t ledger_room = 2 * (2 * mib + 512 * kib) + value_pages * (8 + 2) + frame_index + mib;

// One input: a text of 1 MiB with 1024 events at most. The text is there 14
// times at once: waiting, in its two forms, in the ledger's pages and in the
// text over which the ledger's digest goes. The events are held as values. A
// fill has its message and its rows of the report, as values and as text.
constexpr std::uint64_t fills = 256;
constexpr std::uint64_t input_room = 14 * mib + 1024 * 3 * kib + fills * 24 * kib;
// The answer to one feed request: up to 4 MiB, in a growing text and its copy.
constexpr std::uint64_t snapshot_room = 12 * mib;

// The messages on their way, 8 MiB at most and each of them twice, and one of
// up to 1 MiB while it is read, copied and stored.
constexpr std::uint64_t delivery_room = 2 * 8 * mib + 3 * mib;

// The web library: one list of the system's certificates, what it loads with
// its first connection (no data for the system), and the buffers of one
// connection.
constexpr std::uint64_t certificates = 4 * mib, web_libraries = 4 * mib, connection_room = 256 * kib;

constexpr std::uint64_t status_room = mib;

// The bit of pf_memory_plan_v1::open_places for open lots.
constexpr std::uint32_t open_lots = 1u << 4;
} // namespace

LiveMemory::LiveMemory(const LiveRun& run, std::optional<std::uint64_t> limit,
                       std::optional<std::uint64_t> store_limit)
    : runner::ProcessMemory(limit, store_limit), history_(run.history) {
    // The sender has at most 256 orders on their way. For each request the web
    // library can start one more thread, which looks up a name.
    const auto requests = std::min<std::uint64_t>(256, run.receivers * run.at_once);
    const std::uint64_t feeds = run.feed_url ? 1 : 0;
    const auto lookups = requests + feeds;
    const std::uint64_t threads = (run.status_file ? 1 : 0) + (run.sender ? 2 : 0);
    count_program(threads * (thread_stack + thread_blocks) + lookups * thread_stack);

    std::error_code error;
    const auto status = std::filesystem::status(run.history, error);
    if (!error && std::filesystem::is_fifo(status) && !run.folder.empty() && pipe_.open_in(run.folder)) {
        read_pieces(run.history, run.history_limit, [&](std::string_view piece) {
            if (const int failed = pipe_.write(piece))
                throw std::runtime_error("the history from " + run.history + " can't be kept in a file in " +
                                         run.folder + ": " + std::strerror(failed));
        });
        history_ = pipe_.path();
    } else if (!error && !std::filesystem::is_regular_file(status)) {
        throw std::runtime_error("the memory of a run can only be counted for regular bar files: " + run.history);
    }
    if (!std::ifstream(history_)) throw std::runtime_error("cannot read artifact: " + run.history);
    const auto lines = runner::count_lines(history_);
    rows_ = lines.count ? lines.count - 1 : 0; // the first line names the columns
    const auto array = rows_ * sizeof(pf_bar_t);
    // The engine of a converted strategy keeps its own copy to the end.
    bars_ = run.native ? 0 : array;

    input_ = input_room + (run.feed_snapshots ? snapshot_room : 0);
    delivery_ = run.receivers ? delivery_room : 0;
    if (lookups) {
        // Since 7.87 the library shares one list between the requests of a
        // sender, and makes a new one while the old one is still in use.
        const auto* library = ::curl_version_info(CURLVERSION_NOW);
        const bool shared = library && library->version_num >= 0x075700;
        const auto lists = shared ? std::min<std::uint64_t>(requests, 2) : requests;
        web_ = web_libraries + (lists + feeds) * certificates + lookups * connection_room;
    }
    status_ = run.status_file ? status_room : 0;
    mapped_later_ = frame_index + (lookups ? web_libraries : 0);

    // The program's own bars and the text they are read from are gone when the
    // run has begun, and the parts from the report on come only after that. So
    // the start counts as far as it needs more than those parts.
    const auto start = sum({array, mib, 8 * lines.longest, mapped_later_});
    const auto after = sum({report_room, ledger_room, input_, delivery_, web_, status_});
    reading_ = start > after ? start - after : 0;
}

std::int64_t LiveMemory::bars() const { return static_cast<std::int64_t>(rows_); }

void LiveMemory::add(const pf_memory_plan_v1& plan, const pf_memory_plan_v1& next_bar) {
    if (!plan_) stores_ = plan.store_bytes;
    engine_ = std::max(engine_, sum({plan.fixed_bytes, plan.feed_bytes, plan.request_bytes,
                                     plan.position_bytes, plan.order_bytes, plan.script_bytes,
                                     plan.list_bytes}));
    smallest_stores_ = std::max(smallest_stores_, plan.store_minimum_bytes);
    // A smaller total gives way to that one.
    if (store_limit_) store_limit_ = std::max(*store_limit_, smallest_stores_);
    plan_ = plan;
    open_ |= plan.open_places;
    // A script that can open a lot at every bar has no largest number of lots
    // in a run without an end.
    if (next_bar.position_bytes > plan.position_bytes) open_ |= open_lots;
}

// A live run has no scratch area and records no list of outputs.
runner::ProcessMemory::Parts LiveMemory::counted_parts() const {
    return {{"program", program_}, {"bars", bars_}, {"reading", reading_}, {"engine", engine_},
            {"arena", 0}, {"outputs", 0}, {"report", report_room}, {"ledger", ledger_room},
            {"input", input_}, {"delivery", delivery_}, {"web", web_}, {"status", status_}};
}

std::string LiveMemory::document() const {
    std::string text = "{\"program_name\":\"pineforge-live\"";
    const auto put = [&](const char* name, const std::string& value) {
        text += ",\"" + std::string(name) + "\":" + value;
    };
    // Without the engine's part there is no sum either.
    const auto known = [&](std::uint64_t bytes) { return plan_ ? std::to_string(bytes) : "null"; };
    for (const auto& [name, bytes] : counted_parts())
        put(name, std::string_view(name) == "engine" ? known(bytes) : std::to_string(bytes));
    put("spare", std::to_string(spare()));
    put("stores", known(stores()));
    put("minimum_bytes", known(minimum()));
    put("total_bytes", known(number()));
    // The ledger and the files of the report grow with the inputs. So a machine
    // that keeps its files in memory has no number, only one with a disk.
    put("files_bytes", "null");
    put("container_bytes", "null");
    put("container_disk_bytes", known(container()));
    if (limit_) put("process_memory_limit", std::to_string(*limit_));
    if (!plan_) return text + ",\"open\":null}";
    put("open", open_ ? "{\"engine\":\"" + runner::open_places(open_) + "\"}" : "{}");
    const auto part = [](const char* name, std::uint64_t bytes) {
        return "\"" + std::string(name) + "\":" + std::to_string(bytes);
    };
    put("engine_parts", "{" + part("fixed", plan_->fixed_bytes) + "," + part("feeds", plan_->feed_bytes) + "," +
        part("requests", plan_->request_bytes) + "," + part("position", plan_->position_bytes) + "," +
        part("orders", plan_->order_bytes) + "," + part("script", plan_->script_bytes) + "," +
        part("lists", plan_->list_bytes) + "," + part("smallest_stores", plan_->store_minimum_bytes) + "," +
        part("open_places", open_) + "}");
    return text + "}";
}

std::string LiveMemory::ending(const std::string& told) const {
    return pineforge::detail::LiveMemory::names_sentence(told) + exhausted() +
        "; start again with a larger --process-memory-limit: the run goes on from its ledger" + not_counted();
}

void LiveMemory::hold() {
    runner::ProcessMemory::hold(STDERR_FILENO, "pineforge-live: " + ending() + "\n");
    memory_limited = true;
}

std::string LiveMemory::failure(const std::string& told) const {
    give_back();
    return ending(told);
}

std::uint64_t smallest_total(std::uint64_t bytes, const char* refusal) {
    if (!refusal || *refusal != '{') return 0;
    const auto told = parse_json(refusal);
    const auto *reason = told.find("reason"), *least = told.find("minimum_bytes");
    if (!reason || reason->text() != "value_below_minimum" || !least) return 0;
    const std::uint64_t smallest = std::stoull(least->text());
    if (smallest <= bytes) return 0;
    std::cerr << "pineforge-live: warning: the memory limit of " << bytes << " bytes for the engine's "
                 "stores is below the smallest one; they get " << smallest << " bytes\n";
    return smallest;
}

void steady_threads() {
#ifdef __GLIBC__
    pthread_attr_t usual;
    if (::pthread_attr_init(&usual) || ::pthread_attr_setstacksize(&usual, thread_stack) ||
        ::pthread_setattr_default_np(&usual))
        throw std::runtime_error("cannot set the stack of later threads");
    ::pthread_attr_destroy(&usual);
#endif
}

} // namespace pineforge::live
