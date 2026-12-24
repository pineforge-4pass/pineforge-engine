// SPDX-License-Identifier: Apache-2.0
// The lines of a report file as the rows of a report, alone or joined with those of a replay's file, and the
// recorded values as lists: the text of every value stands, wherever a piece of the file ends and however
// small the room is. In front of a line without a row it stops.
#include <pineforge/report_sink_writer.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {
namespace sink = pineforge::report_sink;
constexpr double inf = std::numeric_limits<double>::infinity();
constexpr double nan = std::numeric_limits<double>::quiet_NaN();
constexpr double most = std::numeric_limits<double>::max();

void require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

struct Rows {
    std::string equity, trades;
    std::uint64_t equity_rows = 0, trades_rows = 0;
    // The lines of a replay's file that aren't taken yet. A call gets so many bytes of them, or the next line.
    const char* replay = nullptr;
    std::size_t replay_piece = 1 << 16;
    double gains = 0, losses = 0, profit = 0; // of the closed trades there
    bool operator==(const Rows& other) const {
        return equity == other.equity && trades == other.trades && equity_rows == other.equity_rows
               && trades_rows == other.trades_rows;
    }
};

// One call. Text and rooms are exactly as large as it is told, so that a sanitizer sees a step beside them.
int take(const std::string& text, Rows& rows, std::size_t& used, std::size_t room = 1 << 16) {
    const std::unique_ptr<char[]> from(new char[text.size()]), equity(new char[room]), trades(new char[room]);
    std::copy(text.begin(), text.end(), from.get());
    pf_report_rows_v1 piece{};
    piece.struct_size = sizeof piece;
    piece.version = 1;
    piece.text = from.get();
    piece.text_size = text.size();
    piece.equity = equity.get();
    piece.trades = trades.get();
    piece.equity_room = piece.trades_room = room;
    std::unique_ptr<char[]> replay;
    if (rows.replay) {
        const char* const line = std::strchr(rows.replay, '\n');
        const std::size_t next = line ? line + 1 - rows.replay : 0;
        piece.replay_size = std::min(std::strlen(rows.replay), std::max(rows.replay_piece, next));
        replay.reset(new char[piece.replay_size]);
        std::copy_n(rows.replay, piece.replay_size, replay.get());
        piece.replay = replay.get();
        piece.gains = rows.gains;
        piece.losses = rows.losses;
        piece.profit = rows.profit;
    }
    const int result = pf_report_rows_take_v1(&piece);
    require(piece.text_used <= text.size() && piece.equity_size <= room && piece.trades_size <= room
            && piece.replay_used <= piece.replay_size, "more than there is");
    if (rows.replay) rows.replay += piece.replay_used;
    rows.gains = piece.gains;
    rows.losses = piece.losses;
    rows.profit = piece.profit;
    used = piece.text_used;
    rows.equity.append(equity.get(), piece.equity_size);
    rows.trades.append(trades.get(), piece.trades_size);
    rows.equity_rows += piece.equity_rows;
    rows.trades_rows += piece.trades_rows;
    return result;
}

// Lists that each get one value of every O line: where it stands there, and whether it is a whole number.
struct Lists {
    std::vector<std::pair<std::uint32_t, std::uint32_t>> asked;
    std::vector<std::string> text;
    std::uint64_t rows = 0;
    bool operator==(const Lists& other) const { return text == other.text && rows == other.rows; }
};

int take(const std::string& text, Lists& lists, std::size_t& used, std::size_t room) {
    const std::unique_ptr<char[]> from(new char[text.size()]);
    std::copy(text.begin(), text.end(), from.get());
    std::vector<std::unique_ptr<char[]>> places;
    std::vector<pf_report_list_v1> parts;
    for (const auto& [value, whole] : lists.asked) {
        places.emplace_back(new char[room]);
        parts.push_back({value, whole, places.back().get(), room, 0});
    }
    pf_report_rows_v1 piece{};
    piece.struct_size = sizeof piece;
    piece.version = 1;
    piece.text = from.get();
    piece.text_size = text.size();
    piece.lists = parts.data();
    piece.list_count = parts.size();
    const int result = pf_report_rows_take_v1(&piece);
    used = piece.text_used;
    lists.rows += piece.list_rows;
    lists.text.resize(parts.size());
    for (std::size_t i = 0; i < parts.size(); ++i) {
        require(used <= text.size() && parts[i].text_size <= room, "more than there is");
        lists.text[i].append(places[i].get(), parts[i].text_size);
    }
    return result;
}

// All of a text, in pieces of one size.
template<class Taken>
Taken in_pieces(const std::string& text, std::size_t size, std::size_t room, Taken rows) {
    std::string piece;
    for (std::size_t at = 0; at < text.size(); at += size) {
        piece += text.substr(at, size);
        int result;
        do {
            std::size_t used;
            result = take(piece, rows, used, room);
            require(result == PF_REPORT_ROWS_TAKEN || (result == PF_REPORT_ROWS_NO_ROOM && used),
                    "a row doesn't fit into an empty room");
            piece.erase(0, used);
        } while (result == PF_REPORT_ROWS_NO_ROOM);
    }
    require(piece.empty(), "a line is left");
    return rows;
}

pf_trade_t trade() {
    pf_trade_t row{};
    row.entry_time = 1700000000000;
    row.exit_time = 1700000060000;
    row.entry_price = 2000;
    row.exit_price = 2010.25;
    row.pnl = 10.25;
    row.pnl_pct = .5125;
    row.is_long = 1;
    row.max_runup = 12;
    row.max_drawdown = 3.5;
    row.qty = 1;
    row.commission = .02;
    row.entry_bar_index = 1;
    row.exit_bar_index = 2;
    row.entry_commission = .01;
    return row;
}

const char first_trade[] =
    R"({"n":1,"side":"long","entry_time":1700000000000,"exit_time":1700000060000,"entry_price":2000.0,)"
    R"("exit_price":2010.25,"qty":1.0,"pnl":10.25,"pnl_pct":0.5125,"max_runup":12.0,"max_drawdown":3.5,)"
    R"("commission":0.02,"entry_bar_index":1,"exit_bar_index":2,"open_at_end":false,)"
    R"("entry_incarnation":7,"entry_commission":0.01},)";

// The widest row there can be, and every value that a report calls missing.
const char widest_trade[] =
    R"({"n":2,"side":"short","entry_time":-9007199254740991,"exit_time":-9007199254740991,)"
    R"("entry_price":-1.7976931348623157e+308,"exit_price":null,"qty":-1.7976931348623157e+308,)"
    R"("pnl":-1.7976931348623157e+308,"pnl_pct":null,"max_runup":-1.7976931348623157e+308,)"
    R"("max_drawdown":-1.7976931348623157e+308,"commission":-0.0,"entry_bar_index":-2147483648,)"
    R"("exit_bar_index":-2147483648,"open_at_end":true,"entry_incarnation":9007199254740991,)"
    R"("entry_commission":null},)";

struct File {
    std::string header, lines, trailer;
};

// What the engine's own writer makes of some rows.
template<class Write>
File written(const std::string& path, const sink::RecordSet& records, Write write) {
    sink::LineWriter writer(pf_report_sink_v1{sizeof(pf_report_sink_v1), 1, path.c_str(), nullptr, nullptr});
    writer.write_header(records);
    write(writer);
    writer.write_trailer();
    std::ifstream file(path, std::ios::binary);
    const std::string all(std::istreambuf_iterator<char>(file), {});
    const auto first = all.find('\n') + 1, last = all.rfind('\n', all.size() - 2) + 1;
    return {all.substr(0, first), all.substr(first, last - first), all.substr(last)};
}

const std::string none = ",null,null,null,null,null,null,null,null,null,null,null,null,null]\n"; // R3 to R15

// With the lines of a replay's file every row gets their values at its end, and none is taken without its line.
// The rows are a point, a trade, a point, a trade that is still open, and a point.
void joined(const File& file, const Rows& plain) {
    const std::string wide = "-1.7976931348623157e+308";
    const std::string lines[] = {
        "[\"Q\",0,-9007199254740991,null,null,\"anchor\",0.0,0.0]\n",
        "[\"R\",1,9007199254740991" + none,
        "[\"Q\",1,1700000000000,1,10.23,\"kernel_open\",-0.0,0.02]\n",
        "[\"R\",2,null" + none,
        "[\"Q\",9007199254740991,1700000000001,9007199254740991," + wide + ",\"terminal_quote\"," + wide + "," + wide
            + "]\n"};
    // The rows from before, each with another end.
    const auto with = [](std::string rows, const std::vector<std::string>& ends) {
        std::size_t at = 0;
        for (const auto& end : ends) {
            at = rows.find("},", at);
            rows.replace(at, 2, end);
            at += end.size();
        }
        return rows;
    };
    const Rows expected{
        with(plain.equity, {
            R"(,"settlement_count":null,"net_profit_sum":null,"equity_basis":"anchor","equity_term":0.0,)"
            R"("open_fee_sum":0.0},)",
            R"(,"settlement_count":1,"net_profit_sum":10.23,"equity_basis":"kernel_open","equity_term":-0.0,)"
            R"("open_fee_sum":0.02},)",
            R"(,"settlement_count":9007199254740991,"net_profit_sum":)" + wide
                + R"(,"equity_basis":"terminal_quote","equity_term":)" + wide + R"(,"open_fee_sum":)" + wide + "},"}),
        with(plain.trades, {R"(,"settlement_index":9007199254740991,"recut":null},)",
                            R"(,"settlement_index":null,"recut":null},)"}), 3, 2};
    std::string all;
    for (const auto& line : lines) all += line;
    for (const std::size_t size : {1, 7, 333, 5000})
        for (const std::size_t room : {1024, 1500, 1 << 16})
            for (const std::size_t replay_piece : {1, 60, 100, 5000}) {
                Rows rows;
                rows.replay = all.c_str();
                rows.replay_piece = replay_piece;
                rows = in_pieces(file.lines, size, room, rows);
                require(rows == expected && !*rows.replay, "joined rows: " + rows.equity + rows.trades);
            }

    // So many rows are taken, and the next one stays behind them with its line.
    const auto part = [&](const std::string& replay, int answer, std::uint64_t taken) {
        const auto some = [](const std::string& rows, std::uint64_t count) {
            std::size_t end = 0;
            while (count--) end = rows.find("},", end) + 2;
            return rows.substr(0, end);
        };
        const std::uint64_t points = (taken + 1) / 2, trades = taken / 2;
        const Rows first{some(expected.equity, points), some(expected.trades, trades), points, trades};
        Rows rows;
        rows.replay = replay.c_str();
        std::size_t used, end = 0, replay_end = 0;
        while (taken--) {
            end = file.lines.find('\n', end) + 1;
            replay_end = replay.find('\n', replay_end) + 1;
        }
        require(take(file.lines, rows, used) == answer && used == end && rows == first
                && rows.replay == replay.c_str() + replay_end, "a row without its line: " + replay);
    };
    part("", PF_REPORT_ROWS_NO_ROOM, 0);
    part(lines[0].substr(0, lines[0].size() - 1), PF_REPORT_ROWS_NO_ROOM, 0);
    part(lines[0] + lines[1].substr(0, 9), PF_REPORT_ROWS_NO_ROOM, 1);
    part("\n", PF_REPORT_ROWS_OTHER_LINE, 0);
    part(lines[1], PF_REPORT_ROWS_OTHER_LINE, 0);                                             // of a trade
    part("[\"S\",10000.0,1.0,0.0]\n", PF_REPORT_ROWS_OTHER_LINE, 0);                          // of no row
    part("[\"Q\",0,1700000000000,1,0.0,\"kernel_open\",0.0,0.0]\n", PF_REPORT_ROWS_OTHER_LINE, 0); // another time
    part("[\"Q\",0,-9007199254740991,null,null,\"anchor\",0.0]\n", PF_REPORT_ROWS_OTHER_LINE, 0);  // a value less
    part("[\"Q\",0,-9007199254740991,null,null,\"anchor\",0.0,0.0,0.0]\n", PF_REPORT_ROWS_OTHER_LINE, 0);
    part(lines[0] + lines[3], PF_REPORT_ROWS_OTHER_LINE, 1);                                  // another trade
    // A row that is only a part of a trade, as 1.16.0 wrote them.
    part(lines[0] + "[\"R\",1,0,\"7\",0,2,[],1,2.0,4.0,1.0,1.0,1.0,1.0,null,null]\n", PF_REPORT_ROWS_OTHER_LINE, 1);
}

void every_value(const std::string& path) {
    // Texts of a script may look like anything: like the end of a line, like values, like another line.
    const std::string trap = "a,\"b\\],7]\n[\"E\",1,2.0,3.0]\x01\xe2\x98\x83";
    const auto file = written(path, {}, [&](sink::LineWriter& writer) {
        writer.write_e({-9007199254740991, 10000, -0.0});
        writer.write_t(1, trade(), 7, -3, "L", "", "");
        writer.write_e({1700000000000, 1e16, 5e-324});
        auto row = trade();
        row.is_long = 0;
        row.open_at_end = 1;
        row.entry_time = row.exit_time = -9007199254740991;
        row.entry_price = row.qty = row.pnl = row.max_runup = row.max_drawdown = -most;
        row.exit_price = inf;
        row.pnl_pct = -inf;
        row.commission = -0.0;
        row.entry_bar_index = row.exit_bar_index = std::numeric_limits<std::int32_t>::min();
        row.entry_commission = nan;
        writer.write_t(2, row, 9007199254740991, 0, trap, trap, std::string(3000, ','));
        writer.write_e({1700000000001, nan, -most});
    });
    const Rows expected{
        R"({"time_ms":-9007199254740991,"equity":10000.0,"open_profit":-0.0},)"
        R"({"time_ms":1700000000000,"equity":1e+16,"open_profit":5e-324},)"
        R"({"time_ms":1700000000001,"equity":null,"open_profit":-1.7976931348623157e+308},)",
        std::string(first_trade) + widest_trade, 3, 2};
    Rows rows;
    std::size_t used;
    const int result = take(file.lines, rows, used);
    require(result == PF_REPORT_ROWS_TAKEN && used == file.lines.size() && rows == expected,
            "rows: " + rows.equity + rows.trades);
    for (std::size_t size = 1; size < 700; ++size)
        for (const std::size_t room : {1024, 1500})
            require(in_pieces(file.lines, size, room, Rows{}) == expected, "pieces of " + std::to_string(size));

    // Without room for one row nothing is taken, and of a header or a trailer never.
    const auto left = [&](const std::string& text, int answer) {
        Rows none;
        require(take(text, none, used, 64) == answer && !used && none == Rows{}, "nothing to take");
    };
    left(file.lines, PF_REPORT_ROWS_NO_ROOM);
    left(file.header, PF_REPORT_ROWS_OTHER_LINE);
    left(file.trailer, PF_REPORT_ROWS_OTHER_LINE);
    joined(file, expected);
}

// With a replay the profits of the closed trades add up in their order, over all calls. The last trade is open.
void profits(const std::string& path) {
    for (const double second : {-3.5, nan}) {
        const double each[] = {10.25, second, .1, -0.0, 7};
        std::string replay;
        const auto file = written(path, {}, [&](sink::LineWriter& writer) {
            auto row = trade();
            for (int i = 0; i < 5; ++i) {
                row.pnl = each[i];
                row.open_at_end = i == 4;
                writer.write_t(i + 1, row, 7, 0, "L", "", "");
                replay += "[\"R\"," + std::to_string(i + 1) + "," + (i == 4 ? "null" : std::to_string(i)) + none;
            }
        });
        const auto same = [](double a, double b) { return a == b || (std::isnan(a) && std::isnan(b)); };
        for (const std::size_t size : {1, 500, 5000}) {
            Rows rows;
            require(in_pieces(file.lines, size, 1024, rows).profit == 0, "sums without a replay");
            rows.replay = replay.c_str();
            rows = in_pieces(file.lines, size, 1024, rows);
            require(rows.trades_rows == 5 && rows.gains == 10.25 + .1 && same(rows.losses, second)
                    && same(rows.profit, 10.25 + second + .1), "the sums of the closed trades");
        }
    }
}

// A list gets the text of its value, and a list of whole numbers gets it without the ".0" behind it.
void recorded_values(const std::string& path) {
    const auto file = written(path, {true, false, false, 3, 0}, [](sink::LineWriter& writer) {
        const double first[] = {4294967295., 7, -0.0}, second[] = {nan, 1.5, 5e-324}, third[] = {0, -most, 1e16};
        const auto write = [&](std::int64_t row, std::int64_t open, std::int64_t close, const double* values) {
            writer.write_o_from(row, open, close, [values](std::size_t i) { return values[i]; }, 3);
        };
        write(0, -9007199254740991, std::numeric_limits<std::int64_t>::min(), first);
        write(1, 1700000000000, 1700000060000, second);
        write(2, 1700000060000, 1700000120000, third);
    });
    // The row's number, its two times, the first value in both forms, and the last one.
    const Lists asked{{{0, 0}, {1, 0}, {2, 0}, {3, 1}, {3, 0}, {5, 0}}, {}};
    const Lists expected{{}, {"0,1,2,", "-9007199254740991,1700000000000,1700000060000,",
        "null,1700000060000,1700000120000,", "4294967295,null,0,", "4294967295.0,null,0.0,", "-0.0,5e-324,1e+16,"}, 3};
    for (std::size_t size = 1; size <= file.lines.size(); ++size)
        for (const std::size_t room : {64, 100, 4096})
            require(in_pieces(file.lines, size, room, asked) == expected, "values in pieces of " + std::to_string(size));

    // A line goes to all lists or to none.
    const auto part = [&](const Lists& lists, int answer, std::size_t room, const Lists& some) {
        Lists taken = lists;
        std::size_t used, end = 0;
        for (std::uint64_t row = 0; row < some.rows; ++row) end = file.lines.find('\n', end) + 1;
        require(take(file.lines, taken, used, room) == answer && used == end && taken == some,
                "a part of a line, or another one, behind " + std::to_string(some.rows));
    };
    part({{{0, 0}, {4, 1}}, {}}, PF_REPORT_ROWS_OTHER_LINE, 4096, {{}, {"0,", "7,"}, 1}); // 1.5 isn't whole
    part({{{0, 0}, {5, 1}}, {}}, PF_REPORT_ROWS_OTHER_LINE, 4096, {{}, {"", ""}, 0});     // and neither is -0.0
    part({{{0, 0}, {6, 0}}, {}}, PF_REPORT_ROWS_OTHER_LINE, 4096, {{}, {"", ""}, 0});     // a line has no more values
    part({{{0, 0}, {1, 0}}, {}}, PF_REPORT_ROWS_NO_ROOM, 40, {{}, {"0,", "-9007199254740991,"}, 1});
}

// Every other line stays with the caller, and so does a trade whose quantity isn't there.
void left_lines(const std::string& path) {
    const auto file = written(path, {true, true, true, 1, 1}, [&](sink::LineWriter& writer) {
        const auto value = [](std::size_t) { return 1.5; };
        pf_output_event_v1_t event{};
        pf_trace_entry_t traced{};
        writer.write_e({1, 2, 3});
        writer.write_o_from(0, 1, 2, value, 1);
        writer.write_v(event, {});
        writer.write_k_from(value, 1);
        writer.write_x(traced, "x");
        writer.write_h(1);
        auto row = trade();
        writer.write_t(1, row, 7, 0, "L", "", "");
        row.qty = nan;
        writer.write_t(2, row, 7, 0, "L", "", "");
    });
    std::string text = file.lines, left;
    Rows rows;
    while (!text.empty()) {
        std::size_t used;
        const int result = take(text, rows, used);
        text.erase(0, used);
        if (result == PF_REPORT_ROWS_TAKEN) break;
        require(result == PF_REPORT_ROWS_OTHER_LINE, "a line that isn't there");
        left += text[2];
        text.erase(0, text.find('\n') + 1);
    }
    require(text.empty() && left == "OVKXHT", "left lines: " + left);
    require(rows == Rows{R"({"time_ms":1,"equity":2.0,"open_profit":3.0},)", first_trade, 1, 1},
            "rows beside other lines");
}

void questions() {
    pf_report_rows_v1 piece{};
    piece.struct_size = sizeof piece;
    piece.version = 1;
    require(pf_report_rows_take_v1(&piece) == PF_REPORT_ROWS_TAKEN && !piece.text_used, "no text");
    piece.text_size = 1;
    require(pf_report_rows_take_v1(&piece) == PF_REPORT_ROWS_INVALID, "no place for the text");
    piece.text_size = 0;
    piece.equity_room = 1;
    require(pf_report_rows_take_v1(&piece) == PF_REPORT_ROWS_INVALID, "no place for the rows");
    piece.equity_room = 0;
    piece.replay_size = 1;
    require(pf_report_rows_take_v1(&piece) == PF_REPORT_ROWS_INVALID, "no lines of a replay");
    piece.replay_size = 0;
    piece.list_count = 1;
    require(pf_report_rows_take_v1(&piece) == PF_REPORT_ROWS_INVALID, "no lists");
    pf_report_list_v1 list{0, 0, nullptr, 1, 0};
    piece.lists = &list;
    require(pf_report_rows_take_v1(&piece) == PF_REPORT_ROWS_INVALID, "no place for the values");
    piece.version = 2;
    require(pf_report_rows_take_v1(&piece) == PF_REPORT_ROWS_INVALID
            && pf_report_rows_take_v1(nullptr) == PF_REPORT_ROWS_INVALID, "another version");
}
} // namespace

int main() {
    const char* tmp = std::getenv("TMPDIR");
    std::string path = std::string(tmp && *tmp ? tmp : "/tmp") + "/pf-report-rows-XXXXXX";
    const int file = mkstemp(path.data());
    if (file < 0) {
        std::cerr << "test_report_rows: no file for the report\n";
        return 1;
    }
    close(file);
    int result = 0;
    try {
        every_value(path);
        profits(path);
        recorded_values(path);
        left_lines(path);
        questions();
        std::cout << "test_report_rows: every value has the text of its line\n";
    } catch (const std::exception& error) {
        std::cerr << "test_report_rows: " << error.what() << '\n';
        result = 1;
    }
    std::remove(path.c_str());
    return result;
}
