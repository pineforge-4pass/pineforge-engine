// SPDX-License-Identifier: Apache-2.0
#ifdef PF_TEST_ORDER_EVENTS_PLUGIN

#include <pineforge/native_host.hpp>

#include <cassert>
#include <optional>

namespace {

pineforge::native_order::Request make_transact(const char* label, const char* comment,
                                               double signed_units,
                                               pineforge::native_order::Trigger trigger) {
    pineforge::native_order::Request req;
    pineforge::native_order::Transact t{};
    t.signed_units = signed_units;
    req.intent = t;
    req.label = label;
    req.comment = comment;
    req.trigger = trigger;
    return req;
}

class OrderEventsStrategy final : public pineforge::NativeStrategyHost {
public:
    void on_native_run_begin() override {
        limit_handle_.reset();
        stop_handle_.reset();
    }

    void on_native_bar(const pineforge::Bar& bar,
                       const pineforge::NativeDecisionContext& ctx) override {
        (void)bar;
        const int idx = ctx.coordinate.interval_index;
        if (idx == 1) {
            const auto mkt = submit(make_transact(
                "mkt_entry", "open market", 1.0, pineforge::native_order::Market{}));
            assert(mkt.status == pineforge::native_order::SubmitStatus::Accepted);

            pineforge::native_order::Limit lim{};
            lim.price = 95.0;
            const auto lres = submit(make_transact("lim_entry", "resting limit", 1.0, lim));
            assert(lres.status == pineforge::native_order::SubmitStatus::Accepted && lres.handle);
            limit_handle_ = lres.handle;

            const auto sres = submit(make_transact(
                "stp_order", "resting stop", -1.0, pineforge::native_order::Stop{90.0}));
            assert(sres.status == pineforge::native_order::SubmitStatus::Accepted && sres.handle);
            stop_handle_ = sres.handle;
        } else if (idx == 2) {
            assert(limit_handle_.has_value());
            pineforge::native_order::Limit lim{};
            lim.price = 97.0;
            const auto rep = replace(
                *limit_handle_, make_transact("lim_entry", "replaced limit", 1.0, lim));
            assert(rep.status == pineforge::native_order::ReplaceStatus::Replaced && rep.successor);
            limit_handle_ = rep.successor;
        } else if (idx == 3) {
            assert(stop_handle_.has_value());
            const auto can = cancel(*stop_handle_);
            assert(can.status == pineforge::native_order::CancelStatus::Cancelled);
            stop_handle_.reset();
        } else if (idx == 4) {
            pineforge::native_order::Limit bad{};
            bad.price = -5.0;
            const auto rej = submit(make_transact("bad_limit", "invalid limit price", 1.0, bad));
            assert(rej.status != pineforge::native_order::SubmitStatus::Accepted);

            const auto cap = submit(make_transact(
                "cap_entry", "exceeds max units", 10.0, pineforge::native_order::Market{}));
            assert(cap.status == pineforge::native_order::SubmitStatus::Accepted);
        } else if (idx == 5) {
            pineforge::native_order::Request flat;
            flat.intent = pineforge::native_order::Flatten{};
            flat.label = "mkt_exit";
            flat.comment = "close all";
            flat.trigger = pineforge::native_order::Market{};
            const auto ex = submit(flat);
            assert(ex.status == pineforge::native_order::SubmitStatus::Accepted);
        }
    }

private:
    std::optional<pineforge::native_order::RequestHandle> limit_handle_;
    std::optional<pineforge::native_order::RequestHandle> stop_handle_;
};

} // namespace

extern "C" {
PF_API void* strategy_create(const char*) {
    try {
        return new OrderEventsStrategy;
    } catch (...) {
        return nullptr;
    }
}
PF_API void strategy_free(void* s) { delete static_cast<OrderEventsStrategy*>(s); }
PF_API void strategy_set_input(void*, const char*, const char*) {}
PF_API void strategy_set_override(void*, const char*, const char*) {}
PF_API void run_backtest(void* s, pineforge::Bar* bars, int n, pineforge::ReportC* out) {
    auto* strategy = static_cast<OrderEventsStrategy*>(s);
    strategy->run(bars, n);
    strategy->fill_report(out);
}
PF_API void run_backtest_full(void* s, pineforge::Bar* bars, int n, const char* input_tf,
                              const char* script_tf, int magnifier, int samples, int distribution,
                              pineforge::ReportC* out) {
    auto* strategy = static_cast<OrderEventsStrategy*>(s);
    strategy->run(bars, n, input_tf ? input_tf : "", script_tf ? script_tf : "", magnifier != 0,
                  samples, static_cast<pineforge::MagnifierDistribution>(distribution));
    strategy->fill_report(out);
}
PF_API void report_free(pineforge::ReportC* out) { pineforge::BacktestEngine::free_report(out); }
PF_API int native_order_events_abi_version() { return pf_abi_version(); }
}

#else

#include "json.hpp"

#include <cassert>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <poll.h>
#include <sstream>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {

namespace fs = std::filesystem;
using pineforge::live::Json;
using pineforge::live::parse_json;

struct RunResult {
    int code = -1;
    std::string out;
    std::string err;
};

struct TempDir {
    fs::path path;
    TempDir() {
        const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        path = fs::temp_directory_path() /
               ("pineforge-order-events-" + std::to_string(::getpid()) + "-" + std::to_string(now));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

void write_text(const fs::path& p, const std::string& content) {
    std::ofstream out(p, std::ios::binary);
    assert(out.good());
    out << content;
    assert(out.good());
}

RunResult run_cmd(const std::vector<std::string>& args) {
    int out_pipe[2]{-1, -1};
    int err_pipe[2]{-1, -1};
    assert(::pipe(out_pipe) == 0);
    assert(::pipe(err_pipe) == 0);
    const pid_t pid = ::fork();
    assert(pid >= 0);
    if (pid == 0) {
        ::dup2(out_pipe[1], STDOUT_FILENO);
        ::dup2(err_pipe[1], STDERR_FILENO);
        ::close(out_pipe[0]); ::close(out_pipe[1]);
        ::close(err_pipe[0]); ::close(err_pipe[1]);
        std::vector<char*> argv;
        argv.reserve(args.size() + 1);
        for (const auto& s : args) argv.push_back(const_cast<char*>(s.c_str()));
        argv.push_back(nullptr);
        ::execv(argv[0], argv.data());
        ::_exit(127);
    }
    ::close(out_pipe[1]);
    ::close(err_pipe[1]);
    RunResult res;
    pollfd fds[2]{{out_pipe[0], POLLIN, 0}, {err_pipe[0], POLLIN, 0}};
    int open_fds = 2;
    char buf[4096];
    while (open_fds > 0) {
        const int rc = ::poll(fds, 2, -1);
        if (rc < 0 && errno == EINTR) continue;
        assert(rc >= 0);
        for (int i = 0; i < 2; ++i) {
            if (fds[i].fd < 0 || !(fds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            const ssize_t n = ::read(fds[i].fd, buf, sizeof buf);
            if (n > 0) {
                (i == 0 ? res.out : res.err).append(buf, static_cast<std::size_t>(n));
            } else if (n == 0 || (n < 0 && errno != EINTR)) {
                ::close(fds[i].fd);
                fds[i].fd = -1;
                --open_fds;
            }
        }
    }
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    res.code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    return res;
}

std::vector<std::string> split_lines(const std::string& text) {
    std::vector<std::string> lines;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty()) lines.push_back(line);
    }
    return lines;
}

} // namespace

int main(int argc, char** argv) {
    assert(argc == 3);
    const std::string runner = argv[1];
    const std::string plugin = argv[2];
    TempDir tmp;

    const fs::path cfg = tmp.path / "native_config.json";
    write_text(cfg,
        "{\"run\":{\"session_key\":\"order-events-test\",\"run_number\":1},"
        "\"clock\":{\"input_tf\":\"1\",\"script_tf\":\"1\",\"timezone\":\"UTC\","
        "\"session\":\"24x7\",\"chart_timezone\":\"UTC\"},"
        "\"instrument\":{\"ticker\":\"MOCK\",\"tickerid\":\"TEST:MOCK\",\"type\":\"crypto\","
        "\"currency\":\"USD\",\"basecurrency\":\"BTC\",\"description\":\"Mock\",\"volumetype\":\"base\"},"
        "\"execution\":{\"initial_capital\":100000,\"point_value\":1,\"account_fx\":1,"
        "\"price_tick\":0.01,\"slippage_ticks\":0,\"fee_kind\":\"Percent\",\"fee_value\":0,"
        "\"quantity_grid\":null,\"close_execution\":\"NextEligiblePoint\",\"max_abs_units\":5,"
        "\"max_open_lots\":null,\"allowed_open_directions\":3,\"initial_margin_fraction\":null}}\n");

    const fs::path warmup = tmp.path / "warmup.csv";
    write_text(warmup, "timestamp,open,high,low,close,volume\n0,100,101,99,100,10\n");

    const fs::path feed = tmp.path / "feed.jsonl";
    write_text(feed,
        "{\"type\":\"bar\",\"bar\":{\"ts_open\":60000,\"o\":100,\"h\":101,\"l\":99,\"c\":100,\"v\":10}}\n"
        "{\"type\":\"bar\",\"bar\":{\"ts_open\":120000,\"o\":100,\"h\":101,\"l\":98,\"c\":100,\"v\":10}}\n"
        "{\"type\":\"bar\",\"bar\":{\"ts_open\":180000,\"o\":100,\"h\":101,\"l\":96,\"c\":99,\"v\":10}}\n"
        "{\"type\":\"bar\",\"bar\":{\"ts_open\":240000,\"o\":99,\"h\":101,\"l\":98,\"c\":100,\"v\":10}}\n"
        "{\"type\":\"bar\",\"bar\":{\"ts_open\":300000,\"o\":100,\"h\":102,\"l\":99,\"c\":101,\"v\":10}}\n"
        "{\"type\":\"bar\",\"bar\":{\"ts_open\":360000,\"o\":101,\"h\":102,\"l\":100,\"c\":101,\"v\":10}}\n");

    const auto make_run_args = [&](const fs::path& ledger, bool order_events,
                                   const std::vector<std::string>& extra = {}) {
        std::vector<std::string> a = {
            runner, "run", "--strategy", plugin, "--native-config", cfg.string(),
            "--warmup", warmup.string(), "--mode", "bars", "--feed", feed.string(),
            "--ledger", ledger.string()};
        if (order_events) a.push_back("--order-events");
        for (const auto& e : extra) a.push_back(e);
        return a;
    };

    const fs::path live_ledger = tmp.path / "live.sqlite3";
    const auto p1 = run_cmd(make_run_args(live_ledger, true, {"--max-events", "2"}));
    assert(p1.code == 0 && parse_json(p1.out).at("inputs_committed").integer<std::uint64_t>() == 2);
    const auto p2 = run_cmd(make_run_args(live_ledger, true));
    assert(p2.code == 0 && parse_json(p2.out).at("inputs_committed").integer<std::uint64_t>() == 6);
    const auto p3 = run_cmd(make_run_args(live_ledger, true));
    assert(p3.code == 0 && parse_json(p3.out).at("inputs_processed").integer<std::uint64_t>() == 0);
    assert(parse_json(p3.out).at("prefix_skipped").integer<std::uint64_t>() == 6);

    const fs::path replay_ledger = tmp.path / "replay.sqlite3";
    const auto r1 = run_cmd(make_run_args(replay_ledger, true));
    assert(r1.code == 0 && parse_json(r1.out).at("inputs_committed").integer<std::uint64_t>() == 6);

    const fs::path window_ledger = tmp.path / "window.sqlite3";
    const auto w1 = run_cmd(make_run_args(window_ledger, true, {"--native-event-retention", "window"}));
    assert(w1.code == 0 && parse_json(w1.out).at("inputs_committed").integer<std::uint64_t>() == 6);

    const auto live_actions = run_cmd({runner, "actions", "--ledger", live_ledger.string(), "--after", "0"});
    const auto replay_actions = run_cmd({runner, "actions", "--ledger", replay_ledger.string(), "--after", "0"});
    const auto window_actions = run_cmd({runner, "actions", "--ledger", window_ledger.string(), "--after", "0"});
    assert(live_actions.code == 0 && replay_actions.code == 0 && window_actions.code == 0);

    const auto live_lines = split_lines(live_actions.out);
    const auto replay_lines = split_lines(replay_actions.out);
    const auto window_lines = split_lines(window_actions.out);
    assert(!live_lines.empty());
    assert(live_lines == replay_lines);
    assert(window_lines == live_lines);

    std::size_t creates = 0, replaces = 0, cancels = 0, rejects = 0, fills = 0;
    bool saw_submit_reject = false, saw_match_reject = false;
    bool saw_limit_replace_97 = false, saw_stop_cancel = false;
    std::uint64_t prev_ordinal = 0;
    std::vector<Json> live_fill_records;
    for (const auto& line : live_lines) {
        const auto rec = parse_json(line);
        const auto kind = rec.at("event").text();
        if (kind == "order_action") {
            assert(rec.at("schema_version").text() == "pineforge-native-order-action/v1");
            live_fill_records.push_back(rec);
            ++fills;
            continue;
        }
        assert(rec.at("schema_version").text() == "pineforge-native-order-event/v1");
        const auto ord = rec.at("kernel_ordinal").integer<std::uint64_t>();
        assert(ord > prev_ordinal);
        prev_ordinal = ord;
        assert(rec.at("bar_index").integer<std::int64_t>() >= 1);
        assert(rec.at("timestamp").integer<std::int64_t>() > 0);
        assert(!rec.at("event_id").text().empty());
        const auto& order = rec.at("order");
        if (kind == "order_create") {
            assert(order.at("incarnation").integer<std::uint64_t>() > 0);
            ++creates;
        } else if (kind == "order_replace") {
            const auto inc = order.at("incarnation").integer<std::uint64_t>();
            const auto pred = order.at("predecessor_incarnation").integer<std::uint64_t>();
            assert(inc > 0 && pred > 0 && inc != pred);
            assert(order.at("kept_handle").value == "false");
            if (order.at("id").text() == "lim_entry" && order.at("limit_price").real() == 97.0)
                saw_limit_replace_97 = true;
            ++replaces;
        } else if (kind == "order_cancel") {
            assert(order.at("incarnation").integer<std::uint64_t>() > 0);
            if (order.at("id").text() == "stp_order" && order.at("trigger").text() == "stop" &&
                order.at("stop_price").real() == 90.0)
                saw_stop_cancel = true;
            ++cancels;
        } else if (kind == "order_reject") {
            const auto stage = order.at("reject_stage").text();
            if (stage == "submit") saw_submit_reject = true;
            if (stage == "match" && order.at("reason").text() == "max_abs_units") saw_match_reject = true;
            ++rejects;
        } else {
            assert(false && "unexpected event kind");
        }
    }
    assert(creates == 5);
    assert(replaces == 1 && saw_limit_replace_97);
    assert(cancels == 1 && saw_stop_cancel);
    assert(rejects == 2 && saw_submit_reject && saw_match_reject);
    assert(fills >= 3);

    // Baseline run without --order-events keeps fills-only journal unchanged.
    const fs::path fills_ledger = tmp.path / "fills_only.sqlite3";
    const auto f1 = run_cmd(make_run_args(fills_ledger, false));
    assert(f1.code == 0);
    const auto fills_actions = run_cmd({runner, "actions", "--ledger", fills_ledger.string(), "--after", "0"});
    assert(fills_actions.code == 0);
    const auto fill_lines = split_lines(fills_actions.out);
    assert(fill_lines.size() == live_fill_records.size());
    for (std::size_t i = 0; i < fill_lines.size(); ++i) {
        const auto rec = parse_json(fill_lines[i]);
        assert(rec.at("event").text() == "order_action");
        assert(rec.at("schema_version").text() == "pineforge-native-order-action/v1");
        assert(rec.at("sequence").dump() == live_fill_records[i].at("sequence").dump());
        assert(rec.at("timestamp").dump() == live_fill_records[i].at("timestamp").dump());
        assert(rec.at("bar_index").dump() == live_fill_records[i].at("bar_index").dump());
        assert(rec.at("order").dump() == live_fill_records[i].at("order").dump());
    }
    std::cout << "PASS test_native_live_order_events: creates=" << creates
              << " replaces=" << replaces << " cancels=" << cancels
              << " rejects=" << rejects << " fills=" << fills << '\n';
    return 0;
}

#endif
