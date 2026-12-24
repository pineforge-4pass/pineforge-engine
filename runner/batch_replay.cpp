// SPDX-License-Identifier: Apache-2.0
#include "batch.hpp"

namespace pineforge::batch {
void Replay::verify(const string& path, const Options& o, const Library& lib, pf_strategy_t state) {
    const auto wire = scan(path, "pf-report-replay", o.identity, [&](char tag, Value&& row) {
        if (tag == 'S') scalars = std::move(row);
        else if (tag == 'R') trades.append(row.dump());
        else if (tag == 'Q') equity.append(row.dump());
        else throw std::runtime_error("unknown replay record");
    });
    check(wire.counts['S'] == 1, "missing or duplicate replay scalars");
    binding = wire.trailer.get("base_sha256").value;
    compare(lib, state);
    trades.rewind();
    equity.rewind();
}
void Replay::compare(const Library& lib, pf_strategy_t state) const {
    auto same = [&](const char* key, double expected) {
        // Two missing values agree; a missing value never agrees with a number.
        const double actual = scalars.at(key).reported();
        check(std::isfinite(expected) ? !std::memcmp(&actual, &expected, sizeof actual) : std::isnan(actual),
              string("replay scalar mismatch: ") + key);
    };
    same("initial_capital", PF_BATCH_API(lib, strategy_initial_capital)(state));
    same("pointvalue", PF_BATCH_API(lib, strategy_report_pointvalue)(state));
    same("net_profit_sum", PF_BATCH_API(lib, strategy_net_profit_sum)(state));
}

ReplayLines::ReplayLines(const string& path, const string& identity) : stream_(path, std::ios::binary) {
    string line;
    check(bool(std::getline(stream_, line)), "no header");
    const auto header = parse(line, true);
    check(header.at("schema").value == "pf-report-replay" && header.at("version").integer() == 1 &&
          header.at("run_id").value == identity, "another file");
    hash_.update(line);
    hash_.update("\n");
}
// One window more, behind the lines that aren't taken yet.
bool ReplayLines::read() {
    text_.erase(0, std::exchange(used_, 0));
    const auto have = text_.size();
    check(have < 1024*1024, "more than one line");
    text_.resize(have + 64*1024);
    stream_.read(text_.data()+have, 64*1024);
    text_.resize(have + static_cast<std::size_t>(stream_.gcount()));
    return text_.size() != have;
}
void ReplayLines::give(pf_report_rows_v1& rows) {
    while (text_.find('\n', used_) == string::npos) check(read(), "no line for the next row");
    rows.replay = text_.data()+used_;
    rows.replay_size = text_.size()-used_;
}
void ReplayLines::taken(const pf_report_rows_v1& rows) {
    hash_.update({text_.data()+used_, static_cast<std::size_t>(rows.replay_used)});
    used_ += rows.replay_used;
    points_ += rows.equity_rows;
    trades_ += rows.trades_rows;
}
void ReplayLines::finish(Replay& replay, const Library& lib, pf_strategy_t state) {
    while (read()) {}
    // The scalars, the trailer and nothing else.
    const auto first = text_.find('\n'), last = text_.size()-1;
    check(first < last && text_.find('\n', first+1) == last, "another end");
    const auto row = parse(string_view(text_).substr(0, first), true);
    const auto trailer = parse(string_view(text_).substr(first+1, last-first-1), true);
    hash_.update({text_.data(), first+1});
    const auto& counts = trailer.at("counts");
    check(row.items.size() == 4 && row.items[0].value == "S" && trailer.at("trailer").value == "pf-report-replay" &&
          trailer.at("version").integer() == 1 && trailer.at("sha256").value == hash_.hex_digest() &&
          counts.keys.size() == 3 && counts.at("S").integer() == 1 &&
          counts.at("Q").integer() == static_cast<int64_t>(points_) &&
          counts.at("R").integer() == static_cast<int64_t>(trades_), "another end");
    replay.scalars = object({{"initial_capital",row.items[1]},{"pointvalue",row.items[2]},
                             {"net_profit_sum",row.items[3]}});
    replay.compare(lib, state);
    replay.binding = trailer.get("base_sha256").value;
    replay.trades.size = trades_;
    replay.equity.size = points_;
}

void Replay::join_trade(Value& trade, std::size_t index) {
    auto row = trades.read();
    check(row.at("n").integer() == static_cast<int64_t>(index+1) &&
          row.at("settlement_index").null() == trade.at("open_at_end").yes(),
          "replay trade alignment mismatch");
    trade["settlement_index"] = row.at("settlement_index");
    Value recut;
    if (!row.at("parent_id").null()) {
        recut = object();
        for (std::size_t i = 2; i < row.keys.size(); ++i)
            recut[row.keys[i]] = std::move(row.items[i]);
    }
    trade["recut"] = std::move(recut);
}
void Replay::join_equity(Value& point, std::size_t index) {
    auto row = equity.read();
    check(row.at("point_index").integer() == static_cast<int64_t>(index) &&
          row.at("time_ms").integer() == point.at("time_ms").integer(),
          "replay equity alignment mismatch");
    auto term = row.at("equity_term").reported();
    const auto& basis = row.at("equity_basis").value;
    if (basis == "anchor") {
        check(index == 0 && row.at("settlement_count").null() && row.at("net_profit_sum").null()
              && term == 0 && !std::signbit(term), "invalid replay anchor");
    } else {
        check((basis == "kernel_open" || basis == "range_end" || basis == "terminal_quote")
              && row.at("settlement_count").integer() >= 0, "invalid replay basis");
        auto net = row.at("net_profit_sum").reported();
        check(net != 0 || !std::signbit(net), "invalid replay sum");
    }
    for (std::size_t i = 2; i < row.keys.size(); ++i)
        point[row.keys[i]] = std::move(row.items[i]);
}
} // namespace pineforge::batch
