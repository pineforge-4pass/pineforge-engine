// SPDX-License-Identifier: Apache-2.0
//
// The index read, percentage and zero cost checks of
// test_pine_trade_samples.cpp, on the rows in
// tests/fixtures/us_equity_captures/test_pine_trade_samples.tsv (private
// fixtures). The file is tab-separated: a header line, then one line per
// case, each flagged market=us_equity. `-` marks a field the case does not
// use. A percent column holds the percent itself or, when the basis column
// is set, the amount whose quotient by the basis is the percent. The ids
// column lists three entry ids separated by commas; the comment belongs to
// the third. A missing or malformed file fails the test.
#include <pineforge/source/pine_strategy_host.hpp>
#include "../src/source/order_link_run.hpp"

#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#ifndef PINEFORGE_US_EQUITY_CAPTURES_FIXTURE_DIR
#error "PINEFORGE_US_EQUITY_CAPTURES_FIXTURE_DIR must name tests/fixtures/us_equity_captures"
#endif

namespace pineforge::source {
struct OrderLinkTest {
    static void record_open(OrderLink& link, int bar, std::int64_t time) {
        link.run_->fill_bar_opens.emplace(bar, time);
    }
};
} // namespace pineforge::source

namespace {
using namespace pineforge;

constexpr std::size_t kRowCount = 6;
constexpr std::size_t kColumns = 21;
constexpr std::size_t kNumbers = 15;
constexpr const char* kMarket = "us_equity";
constexpr const char* kHeader =
    "kind\tmarket\tprice\tqty\tfee\tmark\texit\trunup\topen_loss\tclosed_loss\tbasis"
    "\topen_profit\tclosed_profit\topen_up\topen_down\tclosed_up\tclosed_down\tbar\ttime\tids\tcomment";

enum class Kind { IndexReads, Percentages, ZeroCost };

// Numeric fields in header order, from price to closed_down. A mask names the
// fields a kind needs ('1') and the ones it leaves as '-' ('0').
struct Row {
    Kind kind{};
    double price, qty, fee, mark, exit, runup, open_loss, closed_loss, basis;
    double open_profit, closed_profit, open_up, open_down, closed_up, closed_down;
    int bar = 0;
    std::int64_t time = 0;
    std::vector<std::string> ids;
    std::string comment;
};

int failures = 0;
void check(bool ok, const char* what) {
    if (!ok) {
        ++failures;
        std::fprintf(stderr, "FAIL %s\n", what);
    }
}

void near(double value, double expected, const char* what) {
    if (std::abs(value - expected) <= 0.00005) return;
    ++failures;
    std::fprintf(stderr, "FAIL %s: expected %.10g, got %.10g\n", what, expected, value);
}

std::vector<std::string> split(const std::string& line, char by) {
    std::vector<std::string> cells;
    std::stringstream in(line);
    std::string cell;
    while (std::getline(in, cell, by)) cells.push_back(cell);
    if (!line.empty() && line.back() == by) cells.emplace_back();
    return cells;
}

bool number(const std::string& text, double& out) {
    if (text.empty()) return false;
    char* end = nullptr;
    errno = 0;
    out = std::strtod(text.c_str(), &end);
    return errno == 0 && end == text.c_str() + text.size() && std::isfinite(out);
}

bool whole(const std::string& text, long long& out) {
    if (text.empty()) return false;
    char* end = nullptr;
    errno = 0;
    out = std::strtoll(text.c_str(), &end, 10);
    return errno == 0 && end == text.c_str() + text.size();
}

bool kind(const std::string& text, Kind& out, const char*& mask) {
    if (text == "index_reads") {
        out = Kind::IndexReads;
        mask = "111001110001111";
    } else if (text == "percentages") {
        out = Kind::Percentages;
        mask = "111111111111111";
    } else if (text == "zero_cost") {
        out = Kind::ZeroCost;
        mask = "111001110000000";
    } else {
        return false;
    }
    return true;
}

bool parse(const std::vector<std::string>& cells, Row& r) {
    const char* mask = nullptr;
    if (cells.size() != kColumns || !kind(cells[0], r.kind, mask) || cells[1] != kMarket)
        return false;
    double* fields[kNumbers] = {&r.price, &r.qty, &r.fee, &r.mark, &r.exit, &r.runup,
                                &r.open_loss, &r.closed_loss, &r.basis, &r.open_profit,
                                &r.closed_profit, &r.open_up, &r.open_down, &r.closed_up,
                                &r.closed_down};
    for (std::size_t i = 0; i < kNumbers; ++i) {
        const std::string& cell = cells[2 + i];
        if (mask[i] == '1') {
            if (!number(cell, *fields[i])) return false;
        } else {
            if (cell != "-") return false;
            *fields[i] = std::nan("");
        }
    }
    if (!(r.qty > 0)) return false;
    if (r.kind == Kind::Percentages && r.basis == 0) return false;
    if (r.kind != Kind::IndexReads) {
        for (std::size_t i = 17; i < kColumns; ++i)
            if (cells[i] != "-") return false;
        return true;
    }
    long long bar = 0, time = 0;
    if (!whole(cells[17], bar) || bar < 0 || bar > 1000000000 || !whole(cells[18], time))
        return false;
    r.bar = static_cast<int>(bar);
    r.time = time;
    r.ids = split(cells[19], ',');
    if (r.ids.size() != 3) return false;
    for (const auto& id : r.ids)
        if (id.empty() || id == "-") return false;
    r.comment = cells[20];
    return !r.comment.empty() && r.comment != "-" && r.comment != r.ids[2];
}

// Reads the fixture; on failure returns false with the reason in `error`.
bool load(const std::string& path, std::vector<Row>& rows, std::string& error) {
    std::ifstream in(path);
    if (!in) {
        error = "cannot open " + path;
        return false;
    }
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(line);
    }
    if (lines.empty() || lines[0] != kHeader) {
        error = path + ":1: the header is not '" + kHeader + "'";
        return false;
    }
    for (std::size_t i = 1; i < lines.size(); ++i) {
        if (lines[i].empty() && i + 1 == lines.size()) break;
        Row r{};
        if (!parse(split(lines[i], '\t'), r)) {
            error = path + ":" + std::to_string(i + 1) + ": a row needs "
                    + std::to_string(kColumns) + " fields as named by the header, market "
                    + kMarket + ", and '-' exactly where its kind uses no field";
            return false;
        }
        rows.push_back(r);
    }
    if (rows.size() != kRowCount) {
        error = path + ": expected " + std::to_string(kRowCount) + " rows, read "
                + std::to_string(rows.size());
        return false;
    }
    return true;
}

double percent(const Row& r, double value) {
    return std::isnan(r.basis) ? value : value / r.basis;
}

struct Samples final : source::PineStrategyHost {
    void on_source_bar(const Bar&) override {}

    // A missing trade has empty ids and comments.
    void missing(int i) const {
        check(open_trade_entry_id(i).empty(), "missing open id");
        check(open_trade_entry_comment(i).empty(), "missing open comment");
        check(closed_trade_entry_id(i).empty(), "missing closed id");
        check(closed_trade_entry_comment(i).empty(), "missing closed comment");
        check(closed_trade_exit_id(i).empty(), "missing exit id");
        check(closed_trade_exit_comment(i).empty(), "missing exit comment");
        check(closed_trade_entry_id_equals(i, "") && closed_trade_entry_comment_equals(i, ""),
              "missing entry text did not compare equal to empty text");
        check(closed_trade_exit_id_equals(i, "") && closed_trade_exit_comment_equals(i, ""),
              "missing exit text did not compare equal to empty text");
        check(is_na(open_trade_entry_time(i)) && is_na(open_trade_entry_bar_index(i)),
              "missing open time or bar");
        check(is_na(closed_trade_entry_time(i)) && is_na(closed_trade_entry_bar_index(i)),
              "missing closed time or bar");
        check(is_na(closed_trade_exit_time(i)), "missing exit time");
        check(closed_trade_profit(i) == 0 && closed_trade_profit_percent(i) == 0,
              "missing closed profit and percent");
        check(open_trade_max_runup(i) == 0 && open_trade_max_runup_percent(i) == 0
              && open_trade_max_drawdown(i) == 0 && open_trade_max_drawdown_percent(i) == 0,
              "missing open extremes");
        check(closed_trade_max_runup(i) == 0 && closed_trade_max_runup_percent(i) == 0
              && closed_trade_max_drawdown(i) == 0 && closed_trade_max_drawdown_percent(i) == 0,
              "missing closed extremes");
    }

    void percentages(const Row& r) {
        position_side_ = PositionSide::LONG;
        PyramidEntry lot{};
        lot.price = r.price;
        lot.qty = r.qty;
        lot.entry_commission_account = r.fee / lot.qty;
        lot.max_drawdown = r.open_loss;
        pyramid_entries_.push_back(lot);
        current_bar_.close = r.mark;
        near(open_trade_profit_percent(0), percent(r, r.open_profit), "open profit percent");
        near(open_trade_max_runup_percent(0), percent(r, r.open_up), "open run-up percent");
        near(open_trade_max_drawdown_percent(0), percent(r, r.open_down), "open drawdown percent");
        Trade row = build_close_trade_with_costs(pyramid_entries_.front(), lot.qty,
                                                  r.exit, true, r.fee, r.fee, {});
        row.max_runup = r.runup;
        row.max_drawdown = r.closed_loss;
        trades_.push_back(row);
        near(closed_trade_profit_percent(0), percent(r, r.closed_profit), "closed profit percent");
        near(closed_trade_max_runup_percent(0), percent(r, r.closed_up), "closed run-up percent");
        near(closed_trade_max_drawdown_percent(0), percent(r, r.closed_down),
             "closed drawdown percent");
    }

    void zero_cost(const Row& r) {
        position_side_ = PositionSide::LONG;
        PyramidEntry lot{};
        lot.price = r.price;
        lot.qty = r.qty;
        lot.entry_commission_account = r.fee / lot.qty;
        lot.max_runup = r.runup;
        lot.max_drawdown = r.open_loss;
        pyramid_entries_.push_back(lot);
        Trade row{};
        row.entry_price = r.price;
        row.qty = r.qty;
        row.max_runup = r.runup;
        row.max_drawdown = r.closed_loss;
        trades_.push_back(row);
        check(is_na(open_trade_profit_percent(0)) && is_na(closed_trade_profit_percent(0)),
              "missing return at zero cost");
        check(open_trade_max_runup_percent(0) == 0 && open_trade_max_drawdown_percent(0) == 0
              && closed_trade_max_runup_percent(0) == 0 && closed_trade_max_drawdown_percent(0) == 0,
              "zero cost excursions");
    }

    void index_reads(const Row& r) {
        missing(0);
        missing(na<int>());
        position_side_ = PositionSide::LONG;
        // The hand-built rows bypass settlement, which records the fill bar's open.
        source::OrderLinkTest::record_open(link_, r.bar, r.time);
        for (std::size_t i = 0; i < r.ids.size(); ++i) {
            PyramidEntry lot{};
            Trade trade{};
            lot.entry_id = trade.entry_id = r.ids[i];
            if (i + 1 == r.ids.size()) lot.entry_comment = trade.entry_comment = r.comment;
            lot.price = trade.entry_price = r.price;
            lot.qty = trade.qty = r.qty;
            lot.entry_commission_account = r.fee / r.qty;
            trade.entry_commission = r.fee;
            lot.time = trade.entry_time = r.time;
            lot.entry_bar_index = trade.entry_bar_index = r.bar;
            lot.max_runup = trade.max_runup = r.runup;
            lot.max_drawdown = r.open_loss;
            trade.max_drawdown = r.closed_loss;
            pyramid_entries_.push_back(lot);
            trades_.push_back(trade);
        }
        missing(-1);
        missing(static_cast<int>(r.ids.size()));
        // An na index reads the first trade, both while open and after
        // closing. Blank comments read their entry id; an authored comment
        // stays as written.
        const auto index = na<int>();
        check(open_trade_entry_id(index) == r.ids[0] && closed_trade_entry_id(index) == r.ids[0],
              "na index selects the first trade");
        check(open_trade_entry_time(index) == r.time && closed_trade_entry_time(index) == r.time
              && open_trade_entry_bar_index(index) == r.bar
              && closed_trade_entry_bar_index(index) == r.bar, "first trade time and bar");
        check(open_trade_entry_comment(index) == r.ids[0]
              && closed_trade_entry_comment(index) == r.ids[0]
              && closed_trade_entry_comment_equals(index, r.ids[0])
              && !closed_trade_entry_comment_equals(index, ""), "omitted entry comment");
        check(open_trade_entry_comment(1) == r.ids[1] && closed_trade_entry_comment(1) == r.ids[1],
              "empty entry comment");
        check(closed_trade_entry_comment_equals(1, r.ids[1])
              && !closed_trade_entry_comment_equals(1, ""),
              "empty comment compares as its entry id");
        check(open_trade_entry_comment(2) == r.comment && closed_trade_entry_comment(2) == r.comment,
              "authored entry comment");
        check(closed_trade_entry_comment_equals(2, r.comment)
              && !closed_trade_entry_comment_equals(2, r.ids[2]),
              "authored comment compares as text");
        near(open_trade_max_drawdown(index), r.open_loss, "first open drawdown");
        near(open_trade_max_drawdown_percent(index), percent(r, r.open_down),
             "first open drawdown percent");
        near(open_trade_max_runup(index), r.runup, "first open run-up");
        near(open_trade_max_runup_percent(index), percent(r, r.open_up), "first open run-up percent");
        pyramid_entries_.clear();
        position_side_ = PositionSide::FLAT;
        near(closed_trade_max_drawdown(index), r.closed_loss, "first settled drawdown");
        near(closed_trade_max_drawdown_percent(index), percent(r, r.closed_down),
             "first settled drawdown percent");
        near(closed_trade_max_runup(index), r.runup, "first settled run-up");
        near(closed_trade_max_runup_percent(index), percent(r, r.closed_up),
             "first settled run-up percent");
    }
};
} // namespace

int main() {
    const std::string path =
        PINEFORGE_US_EQUITY_CAPTURES_FIXTURE_DIR "/test_pine_trade_samples.tsv";
    std::vector<Row> rows;
    std::string error;
    if (!load(path, rows, error)) {
        std::fprintf(stderr, "FAIL: private fixture: %s\n", error.c_str());
        return 1;
    }
    for (const auto& r : rows) {
        switch (r.kind) {
        case Kind::IndexReads: Samples{}.index_reads(r); break;
        case Kind::Percentages: Samples{}.percentages(r); break;
        case Kind::ZeroCost: Samples{}.zero_cost(r); break;
        }
    }
    return failures == 0 ? 0 : 1;
}
