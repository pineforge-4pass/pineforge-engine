// The blocks of a result file: what LineWriter writes for a descriptor of
// version 2, read back by a reader that only knows the page of the format.
#include "report_sink_failure_fixture.hpp"
#include "result_file_fixture.hpp"
#include "../src/report_sink_writer.hpp"

#include <pineforge/version.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>

namespace {
namespace sink = pineforge::report_sink;
using cr150_w1::Directory;
using cr150_w1::FileSizeLimit;
using cr150_w1::Socket;
using cr150_w1::require;
using result_file::Numbers;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr double infinite = std::numeric_limits<double>::infinity();
constexpr std::int64_t start = INT64_C(1700000000000), step = 900000;

// Numbers that look like chance and are the same in every run.
std::uint64_t mixed(std::uint64_t i) {
    i = (i + 1) * UINT64_C(0x9e3779b97f4a7c15);
    i = (i ^ (i >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    i = (i ^ (i >> 27)) * UINT64_C(0x94d049bb133111eb);
    return i ^ (i >> 31);
}

struct Deal {
    pf_trade_t trade{};
    std::uint64_t incarnation = 0;
    std::int64_t cause = 0;
    std::array<std::string, 3> texts; // entry id, exit id, exit comment
};
struct Plot { std::int64_t open = 0, close = 0; std::vector<double> values; };
struct Event { pf_output_event_v1_t event{}; std::optional<std::string> message; };
struct Note { std::int64_t time = 0; std::int32_t bar = 0; std::string name; double value = 0.0; };
struct Rows {
    std::vector<pf_equity_point_t> points;
    std::vector<Deal> deals;
    bool outputs = false;
    std::size_t slots = 0;
    std::vector<Plot> plots;
    std::vector<Event> events;
    std::vector<double> constants;
    std::vector<Note> notes;
    std::vector<std::uint64_t> hashes;
};

// The doubles stand in the order of the columns: entry price, exit price, qty,
// pnl, pnl_pct, max_runup, max_drawdown, commission and entry_commission.
Deal deal(bool is_long, std::int64_t entry, std::int64_t leave, const std::array<double, 9>& values,
          std::int32_t from, std::int32_t to, bool open, std::uint64_t incarnation,
          std::int64_t cause, std::array<std::string, 3> texts) {
    Deal made;
    auto& trade = made.trade;
    trade.is_long = is_long;
    trade.entry_time = entry;
    trade.exit_time = leave;
    trade.entry_price = values[0];
    trade.exit_price = values[1];
    trade.qty = values[2];
    trade.pnl = values[3];
    trade.pnl_pct = values[4];
    trade.max_runup = values[5];
    trade.max_drawdown = values[6];
    trade.commission = values[7];
    trade.entry_commission = values[8];
    trade.entry_bar_index = from;
    trade.exit_bar_index = to;
    trade.open_at_end = open;
    made.incarnation = incarnation;
    made.cause = cause;
    made.texts = std::move(texts);
    return made;
}

Event event(std::uint64_t sequence, std::int32_t output, std::int32_t bar, std::int64_t open,
            std::int64_t close, std::uint32_t ordinal, std::uint32_t confirmed, double value,
            std::uint64_t hash, std::optional<std::string> message) {
    Event made;
    made.event.sequence = sequence;
    made.event.output_index = output;
    made.event.bar_index = bar;
    made.event.bar_open_ms = open;
    made.event.bar_close_ms = close;
    made.event.ordinal_in_bar = ordinal;
    made.event.confirmed = confirmed;
    made.event.value = value;
    made.event.message_hash64 = hash;
    made.message = std::move(message);
    return made;
}

// Trades change the base of the account, and the fees of the open lots lie
// between the equity and the open profit.
std::vector<pf_equity_point_t> curve(int count) {
    std::vector<pf_equity_point_t> points;
    double base = 10000.0;
    std::int64_t seed = 12345;
    for (int row = 0; row < count; ++row) {
        seed = (seed * INT64_C(1103515245) + 12345) % (INT64_C(1) << 31);
        if (row % 37 == 36) base += static_cast<double>(seed % 2001 - 1000) / 7.0;
        const bool flat = row % 37 > 30;
        const double gain = flat ? 0.0 : static_cast<double>(seed % 40001 - 20000) / 100.0 * 0.137;
        const double fees = flat ? 0.0 : 13.7 * 0.0004 * (100 + row / 37);
        points.push_back({start + row * step + (row >= 96 ? 200 * step : 0), base + (gain - fees), gain});
    }
    return points;
}

// Every second trade hands over its texts in pieces, as a run does.
void write_deal(sink::LineWriter& writer, std::size_t number, const Deal& deal) {
    const auto n = static_cast<std::int64_t>(number) + 1;
    if (number % 2 == 0)
        return writer.write_t(n, deal.trade, deal.incarnation, deal.cause,
                              deal.texts[0], deal.texts[1], deal.texts[2]);
    using Field = pineforge::report::TradeTextV1;
    writer.write_trade_fields(n, deal.trade, deal.incarnation, deal.cause,
        [&](Field field, const std::function<void(std::string_view)>& piece) {
            const std::string_view text = deal.texts[field == Field::EntryId ? 0
                                                     : field == Field::ExitId ? 1 : 2];
            for (std::size_t at = 0; at < text.size(); at += 1000) piece(text.substr(at, 1000));
        });
}

// A run hands over its plotted values one by one.
sink::LineWriter::ValueAt values_of(const double* values) {
    return [values](std::size_t i) { return values[i]; };
}

sink::Trailer write(sink::LineWriter& writer, const Rows& rows) {
    writer.write_header({rows.outputs, !rows.notes.empty(), !rows.hashes.empty(),
                         static_cast<std::int64_t>(rows.slots),
                         static_cast<std::int64_t>(rows.constants.size())});
    const auto most = std::max({rows.points.size(), rows.deals.size(), rows.plots.size(),
                                rows.events.size(), rows.notes.size(), rows.hashes.size()});
    for (std::size_t i = 0; i < most; ++i) {
        if (i < rows.points.size()) writer.write_e(rows.points[i]);
        if (i < rows.deals.size()) write_deal(writer, i, rows.deals[i]);
        if (i < rows.plots.size()) {
            const auto& plot = rows.plots[i];
            writer.write_o_from(static_cast<std::int64_t>(i), plot.open, plot.close,
                                values_of(plot.values.data()),
                                static_cast<std::int64_t>(plot.values.size()));
        }
        if (i < rows.events.size()) {
            auto event = rows.events[i].event;
            const auto& message = rows.events[i].message;
            event.message = message ? message->c_str() : nullptr;
            writer.write_v(event, message ? std::string_view(*message) : std::string_view());
        }
        if (i < rows.notes.size()) {
            const auto& note = rows.notes[i];
            writer.write_x({note.time, note.bar, 0, note.value}, note.name);
        }
        if (i < rows.hashes.size()) writer.write_h(rows.hashes[i]);
    }
    if (rows.outputs)
        writer.write_k_from(values_of(rows.constants.data()),
                            static_cast<std::int64_t>(rows.constants.size()));
    return writer.write_trailer();
}

pf_report_sink_blocks_v1 blocks(const std::string& path, const char* name = nullptr,
                                const char* origin = nullptr, std::uint32_t more = 0) {
    return {{sizeof(pf_report_sink_blocks_v1), 2, path.c_str(), name, nullptr}, origin, more, 0};
}

std::string bytes_of(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

struct Written {
    std::string bytes;
    result_file::File file;
    pf_report_sink_diagnostics_v1 diagnostics;
    sink::Trailer trailer;

    std::string_view part(std::string_view kind, std::size_t number = 0) const {
        const auto& block = file.block(kind, number);
        return std::string_view(bytes).substr(block.at, block.length);
    }
};

Written alone(const Rows& rows) {
    Directory directory;
    const auto path = directory.file("blocks");
    const auto descriptor = blocks(path);
    sink::LineWriter writer(descriptor.sink);
    Written made{};
    made.trailer = write(writer, rows);
    made.diagnostics = writer.diagnostics();
    made.bytes = bytes_of(path);
    made.file = result_file::read(made.bytes);
    require(made.file.sum == made.trailer.sha256_hex, "the receipt has another check sum than the end");
    return made;
}

// The rows in both forms: blocks, counts and diagnostics say what the lines say.
Written written(const Rows& rows) {
    auto made = alone(rows);
    Directory directory;
    const auto path = directory.file("lines");
    const pf_report_sink_v1 descriptor{sizeof descriptor, 1, path.c_str(), nullptr, nullptr};
    sink::LineWriter writer(descriptor);
    const auto want = write(writer, rows);
    const auto& got = made.trailer;
    require(got.count_e == want.count_e && got.count_t == want.count_t && got.count_o == want.count_o
                && got.count_v == want.count_v && got.count_k == want.count_k
                && got.count_x == want.count_x && got.count_h == want.count_h,
            "the counts of both forms differ");
    const auto has = [&](std::string_view kind) {
        return std::any_of(made.file.counts.begin(), made.file.counts.end(),
                           [&](const auto& table) { return table.first == kind; });
    };
    require(want.tables == 0
                && got.tables == (has("events") ? PF_REPORT_SINK_HAS_OUTPUTS : 0)
                                     + (has("trace") ? PF_REPORT_SINK_HAS_TRACE : 0)
                                     + (has("hashes") ? PF_REPORT_SINK_HAS_HASHES : 0),
            "the trailer names other tables than the end");
    const auto diagnostics = writer.diagnostics();
    require(std::memcmp(&diagnostics, &made.diagnostics, sizeof diagnostics) == 0,
            "the diagnostics of both forms differ");
    result_file::need_same_rows(bytes_of(path), made.file);
    return made;
}

std::string hex(std::string_view bytes) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string text;
    for (const char byte : bytes) {
        text += digits[static_cast<unsigned char>(byte) >> 4];
        text += digits[static_cast<unsigned char>(byte) & 15];
    }
    return text;
}

std::string refusal(sink::LineWriter& writer, const std::function<void(sink::LineWriter&)>& act) {
    try {
        act(writer);
    } catch (const sink::WriterError& error) {
        return std::string(error.what()) + " (" + std::to_string(static_cast<int>(error.reason())) + ", "
            + std::to_string(error.error_number()) + ")";
    }
    return "accepted";
}

// Form, power of ten and bytes of each column, for a failure to tell.
std::string shape(const result_file::Block& block) {
    auto text = block.kind + ", " + std::to_string(block.rows) + " rows, "
        + std::to_string(block.length) + " bytes:";
    for (const auto& column : block.columns) {
        text += ' ' + std::to_string(column.form);
        if (column.k >= 0) text += '/' + std::to_string(column.k);
        text += '=' + std::to_string(column.bytes);
    }
    return text;
}

constexpr const char* small_equity =
    "5046524553554c54010000003c00000080000000000000000300000000000000657175697479000003000000"
    "00000000120000001900000019000000010068e5cf8b0100001500000074b701dd6d000b7bdae1f785c340b2"
    "d7bb3f1a7fc3405a2a6f470c8fc3400073a25d85941f0cc0bb66f2cd363f31c09ad36531b1492d40";
constexpr const char* small_trades =
    "5046524553554c540100000084000000e9010000000000000200000000000000747261646573000015000000"
    "000000000b0000001b0000001000000010000000110000001100000011000000110000001100000011000000"
    "11000000110000000b0000000b0000000b0000000b0000000b0000001b000000160000001e00000011000000"
    "0101000000000000000102060200000001040000000000000001026c6f6e6773686f727402090120122ad08b"
    "0100001700000010552201004553d08b010000170000001055220000000000005059400000000000e0594000"
    "0000000000e059400000000000005a40000000000000000040f0a7c64b3789c13f002aa913d044581140cf18"
    "e6046d72b4bf00bb02e45e73210140cc41a2506e06e2bf002aa913d044581740000000000000f83f00000000"
    "00000002c0c630276893a302c000bada8afd65f7c43ff586fbc8ad49873f0105000000000000000328010800"
    "000000000000032801000000000000000001020101000000000000000102010000000000000000020c060200"
    "000001040000000000000001024c6f6e6753686f727402090602000000010000000000000000030445786974"
    "0209060200000001000000000000000004c0612072656d61726b2c20c3bc02090023dbf97e6abcb43ffbb726"
    "38503b773f";

// The bytes that the reference of the format makes of the same values.
void reference_bytes() {
    Rows small;
    small.points = {{start, 0x1.385f7e1da7b0bp+13, -0x1.c1f94855da273p+1},
                    {start + step, 0x1.37f1a3fbbd7b2p+13, -0x1.13f36cdf266bbp+4},
                    {start + 2 * step, 0x1.38f0c476f2a5ap+13, 0x1.d49b13165d39ap+3}};
    small.deals = {
        deal(true, 1700004500000, 1700007200000,
             {101.25, 103.5, 2.0, 0x1.15844d013a92ap+2, 0x1.121735ee402bbp+1, 0x1.75844d013a92ap+2,
              -2.25, 0x1.4f765fd8adabap-3, 0x1.4bc6a7ef9db23p-4},
             5, 8, false, 1, 0, {"Long", "Exit", ""}),
        deal(false, 1700009000000, 1700011700000,
             {103.5, 104.0, 0x1.189374bc6a7f0p-3, -0x1.4726d04e618cfp-4, -0x1.2066e50a241ccp-1, 1.5,
              -0x1.2a393682730c6p+1, 0x1.749adc8fb86f5p-7, 0x1.73b503826b7fbp-8},
             10, 13, true, 2, 3, {"Short", "", "a remark, \xc3\xbc"})};
    const auto first = written(small);
    require(hex(first.part("equity")) == small_equity, "other bytes: " + shape(first.file.block("equity")));
    require(hex(first.part("trades")) == small_trades, "other bytes: " + shape(first.file.block("trades")));

    Rows many;
    many.outputs = true;
    many.points = curve(300);
    const auto time = [&](std::size_t row) { return many.points[row].time_ms; };
    many.events = {event(0, 1, 7, time(7), time(7) + step, 0, 1, none, 0xdeadbeef, "crossed"),
                   event(1, 1, 9, time(9), INT64_MIN, 0, 1, 2.5, UINT64_C(0x0123456789abcdef), {}),
                   event(2, 2, 9, INT64_MIN, INT64_MIN, 1, 0, -0.0, UINT64_MAX, ""),
                   event(3, 1, 12, time(12), time(12) + step, 0, 1, none, 0xdeadbeef, "crossed")};
    many.constants = {70.0, 30.0, none};
    for (int row = 0; row < 200; ++row)
        many.notes.push_back({time(static_cast<std::size_t>(row / 2)), row / 2,
                              row % 2 ? "fast" : "slow", row < 4 ? none : row / 3.0});
    for (std::uint64_t row = 0; row < 300; ++row)
        many.hashes.push_back(row * UINT64_C(0x9e3779b97f4a7c15));
    const auto second = written(many);

    Rows edge; // the lines have no whole number of more than 53 bits
    edge.outputs = true;
    edge.events = {event(UINT64_MAX, -5, 0, 0, 0, 0, 0, 1.0, 0, std::string(70000, 'x')),
                   event(0, 5, 0, 0, 0, 0, 0, 1.0, UINT64_MAX, std::string("\0\t\"\\", 4))};
    const auto third = alone(edge);

    const struct { const Written& made; const char* kind; std::size_t length; const char* sum; } parts[] = {
        {second, "equity", 1795, "346fb28b08316b9c5034d117cb58f090f04230ca550d0bacfdd700f6fa5e604e"},
        {second, "events", 315, "4ffd0778b43e1f43a1fe1e72f0c1c315ede7d70e12d728f1b4ff976b8b9c30c5"},
        {second, "constant", 87, "4a484eda66048e3952376a19c6c5cecfec22966c100f75e3e71d71e1e2b92958"},
        {second, "trace", 966, "f918c3a4560b108f653d7b3e6b2f2558f1f79b19eed266a1cde17dbf56e12429"},
        {second, "hashes", 72, "c29191a7b81a059e214182806a591fbeca9c9232afc913827a0f19f2c6fc6d05"},
        {third, "events", 70240, "b0641bd81088f0b4096079dc4195fd10f52552e0105f67e42244dc89a6552185"},
        {third, "constant", 48, "3516dad3dff9759be581cf76723df84989c344ce68b7c04291f1daa2d4325d37"},
    };
    for (const auto& [made, kind, length, sum] : parts) {
        sink::Sha256 hash;
        hash.update(made.part(kind));
        require(made.part(kind).size() == length && hash.hex_digest() == sum,
                "other bytes: " + shape(made.file.block(kind)));
    }
}

void head() {
    Directory directory;
    const auto path = directory.file("head");
    const auto text = [&](const pf_report_sink_blocks_v1& descriptor, const sink::RecordSet& set) {
        sink::LineWriter writer(descriptor.sink);
        writer.write_header(set);
        writer.write_trailer();
        const auto file = result_file::read(bytes_of(path));
        require(file.more == descriptor.more, "the end has another mark `more`");
        return file.head;
    };
    const std::string version = PINEFORGE_VERSION_STRING;
    const std::string equity = R"("equity":[["time_ms","i64","unix_ms"],["equity","f64?","account_ccy"],)"
                               R"(["open_profit","f64?","account_ccy"]])";
    const std::string trades = R"("trades":[["n","i64",""],["side","str",""],["entry_time","i64","unix_ms"],)"
        R"(["exit_time","i64","unix_ms"],["entry_price","f64?","quote_ccy"],["exit_price","f64?","quote_ccy"],)"
        R"(["qty","f64?","qty"],["pnl","f64?","account_ccy"],["pnl_pct","f64?","percent"],)"
        R"(["max_runup","f64?","account_ccy"],["max_drawdown","f64?","account_ccy"],)"
        R"(["commission","f64?","account_ccy"],["entry_bar_index","i64","script_bar"],)"
        R"(["exit_bar_index","i64","script_bar"],["open_at_end","bool",""],["entry_incarnation","u64",""],)"
        R"(["close_cause","i64",""],["entry_id","str",""],["exit_id","str",""],["exit_comment","str",""],)"
        R"(["entry_commission","f64?","account_ccy"]])";
    const auto least = text(blocks(path), {false, false, false, 7, 7});
    require(least == R"({"schema":"pineforge-result","version":1,"run_id":"","engine":")" + version
                + R"(","tables":{)" + equity + "," + trades + R"(},"origin":{}})",
            "the head of a run with nothing in it: " + least);
    const char* origin = R"({"codegen":{"version":"1"}, "feed":{}})";
    const auto most = text(blocks(path, "a \"name\"\nwith \xc3\xbc, \xff and \x01", origin, 1),
                           {true, true, true, 300, 2});
    require(most == R"({"schema":"pineforge-result","version":1,"run_id":"a \"name\"\u000awith )"
                + std::string("\xc3\xbc, \xef\xbf\xbd") + R"( and \u0001","engine":")" + version
                + R"(","tables":{)" + equity + "," + trades
                + R"(,"series":[["row","i64",""],["open_ms","i64?","unix_ms"],["close_ms","i64?","unix_ms"],)"
                  R"(["v","f64?","",300]],"events":[["sequence","u64",""],["output_index","i64",""],)"
                  R"(["bar_index","i64",""],["bar_open_ms","i64?","unix_ms"],["bar_close_ms","i64?","unix_ms"],)"
                  R"(["ordinal_in_bar","i64",""],["phase","i64",""],["confirmed","i64",""],["value","f64?",""],)"
                  R"(["message_hash64","hex64",""],["message","str?",""]],"constant":[["c","f64?","",2]],)"
                  R"("trace":[["timestamp","i64","unix_ms"],["bar_index","i64",""],["name","str",""],)"
                  R"(["value","f64?",""]],"hashes":[["hash","hex64",""]]},"origin":)" + origin + "}",
            "the head of a run with everything in it: " + most);
}

void nothing() {
    const auto made = written({});
    require(made.file.blocks.empty()
                && made.file.counts == decltype(made.file.counts){{"equity", 0}, {"trades", 0}},
            "a run without a row has rows");
}

// Each list gets the shortest encoding, and with it the length that the page tells.
void encodings() {
    using Whole = std::uint64_t (*)(std::uint64_t);
    const struct { const char* what; std::uint64_t rows; Whole value; int form; std::size_t bytes; } lists[] = {
        {"numbers in no order", 100, [](std::uint64_t i) { return mixed(i); }, 0, 801},
        {"one number", 1, [](std::uint64_t) { return UINT64_C(7); }, 0, 9},
        {"two equal numbers", 2, [](std::uint64_t) { return UINT64_C(7); }, 1, 10},
        {"numbers in a small range", 100, [](std::uint64_t i) { return 1000 + mixed(i) % 100; }, 1, 98},
        {"numbers around zero, without a sign", 100, [](std::uint64_t i) { return mixed(i) % 100 - 50; }, 2, 117},
        {"equal steps", 100, [](std::uint64_t i) { return i * 1000; }, 2, 18},
        {"steps in a small range", 100, [](std::uint64_t i) { return i * 1000 + mixed(i) % 3; }, 2, 56},
        {"equal steps of steps", 100, [](std::uint64_t i) { return i * i * 1000; }, 3, 165},
        {"more than one group", 300, [](std::uint64_t i) { return i < 128 ? i % 2 : i % 64; }, 1, 9 + 17 + 97 + 34},
    };
    for (const auto& [what, count, value, form, bytes] : lists) {
        Rows rows;
        for (std::uint64_t i = 0; i < count; ++i) rows.hashes.push_back(value(i));
        const auto file = written(rows).file;
        const auto& column = file.block("hashes").columns[0];
        require(column.form == form && column.bytes == bytes, std::string(what) + ": " + shape(file.block("hashes")));
    }
    // A signed column has its least number below zero.
    Rows times;
    for (std::uint64_t i = 0; i < 100; ++i)
        times.notes.push_back({static_cast<std::int64_t>(mixed(i) % 100) - 50, 0, "n", 0.0});
    const auto signs = written(times).file;
    require(signs.block("trace").columns[0].form == 1 && signs.block("trace").columns[0].bytes == 98,
            "small numbers of both signs: " + shape(signs.block("trace")));

    using Real = double (*)(std::uint64_t);
    const struct { const char* what; Real value; int form, k; } reals[] = {
        {"prices with two decimals",
         [](std::uint64_t i) { return static_cast<double>(10000 + mixed(i) % 500) / 100.0; }, 4, 2},
        {"whole numbers", [](std::uint64_t i) { return static_cast<double>(mixed(i) % 1000); }, 4, 0},
        {"a small part of a price",
         [](std::uint64_t i) { return static_cast<double>(mixed(i) % 1000) / 1e8; }, 4, 8},
        {"averages of prices",
         [](std::uint64_t i) { return static_cast<double>(10000 + mixed(i) % 500) / 100.0 / 14.0; }, 4, -2},
        {"no value at all", [](std::uint64_t) { return none; }, 4, 0},
        {"numbers of every size",
         [](std::uint64_t i) { return result_file::double_of(mixed(i) & ~(UINT64_C(1) << 62)); }, 0, -1},
    };
    Rows plots;
    plots.outputs = true;
    plots.slots = std::size(reals);
    for (std::uint64_t i = 0; i < 100; ++i) {
        Plot plot;
        for (const auto& real : reals) plot.values.push_back(real.value(i));
        plots.plots.push_back(plot);
    }
    const auto file = written(plots).file;
    for (std::size_t i = 0; i < std::size(reals); ++i) {
        const auto& column = file.block("series").columns[3 + i];
        require(column.form == reals[i].form && (reals[i].k == -2 || column.k == reals[i].k),
                std::string(reals[i].what) + ": " + shape(file.block("series")));
    }
}

// The equity is a sum with the open profit, also over rows without both of
// them. Where only one of them is missing, there is no such sum.
void equity_as_a_sum() {
    Rows rows;
    rows.points = curve(300);
    for (const std::size_t row : {0, 1, 2, 100}) rows.points[row].equity = rows.points[row].open_profit = none;
    const auto both = written(rows).file;
    require(both.block("equity").columns[1].form == 5, "rows without both: " + shape(both.block("equity")));
    rows.points[200].open_profit = infinite;
    const auto one = written(rows).file;
    require(one.block("equity").columns[1].form != 5, "a row without one: " + shape(one.block("equity")));
}

void edges() {
    const double values[] = {0.0, -0.0, 5e-324, 1.7976931348623157e308, -2.2250738585072014e-308, 0.1 + 0.2,
                             0x1p53, 0x1p53 + 2.0, 1e22, 123456.789, none, infinite, -infinite};
    const std::string texts[] = {"", "plain", std::string("a\0b", 3), "\xff", "a\xc3", "\xe2\x82",
                                 "\xed\xa0\x80", "\xf4\x90\x80\x80", "\xc0\xaf", "\xc3\xa9",
                                 "\n\"\\", "\xf0\x9f\x99\x82", "plain"};
    constexpr auto count = std::size(values);
    static_assert(std::size(texts) == count);
    Rows rows;
    rows.outputs = true;
    rows.slots = count + 1;
    rows.constants.assign(std::begin(values), std::end(values));
    for (std::size_t row = 0; row < count; ++row) {
        const auto bar = static_cast<std::int32_t>(row);
        const auto time = start + bar * step;
        const auto value = [&](std::size_t more) { return values[(row + more) % count]; };
        const auto text = [&](std::size_t more) { return texts[(row + more) % count]; };
        rows.points.push_back({time, value(0), value(1)});
        rows.deals.push_back(deal(row % 3 == 0, time, time + step,
            {value(0), value(1), value(2), value(3), value(4), value(5), value(6), value(7), value(8)},
            bar, bar + 1, row % 5 == 0, row, -bar, {text(0), text(1), text(2)}));
        // Each value in a column of its own, and all of them in the last one.
        rows.plots.push_back({row == 3 ? INT64_MIN : time, row > 7 ? INT64_MIN : time + step,
                              {std::begin(values), std::end(values)}});
        rows.plots.back().values.push_back(value(0));
        rows.events.push_back(event(row, bar, bar, row == 1 ? INT64_MIN : time, INT64_MIN, 1, 1, value(0),
                                    mixed(row), row % 4 == 3 ? std::nullopt : std::optional(text(0))));
        rows.notes.push_back({time, bar, text(0), value(0)});
    }
    written(rows);

    Rows big; // more than the 53 bits that the lines take
    big.outputs = true;
    big.events = {event(UINT64_MAX, INT32_MIN, INT32_MAX, INT64_MAX, INT64_MIN, UINT32_MAX, 1, 1.0, 0, {}),
                  event(0, 0, 0, INT64_MIN + 1, 0, 0, 0, 1.0, UINT64_MAX, "")};
    big.notes = {{INT64_MAX, 1, "n", 1.0}, {INT64_MIN, 2, "n", 1.0}, {-1, 3, "n", 1.0}};
    big.deals = {deal(true, INT64_MIN, INT64_MAX, {}, 0, 0, false, UINT64_MAX, INT64_MIN, {"", "", ""})};
    const auto file = alone(big).file;
    const auto numbers = [&](const char* kind, std::size_t column) { return file.block(kind).columns[column].numbers; };
    constexpr auto top = UINT64_C(1) << 63;
    require(numbers("events", 0) == Numbers{UINT64_MAX, 0} && numbers("events", 9) == Numbers{0, UINT64_MAX}
                && numbers("events", 1) == Numbers{UINT64_MAX - INT32_MAX, 0}
                && numbers("events", 3) == Numbers{top - 1, top + 1} && numbers("events", 4) == Numbers{top, 0}
                && numbers("events", 5) == Numbers{UINT32_MAX, 0},
            "whole numbers of an event at their ends");
    require(numbers("trace", 0) == Numbers{top - 1, top, UINT64_MAX}, "times at their ends");
    require(numbers("trades", 2) == Numbers{top} && numbers("trades", 3) == Numbers{top - 1}
                && numbers("trades", 15) == Numbers{UINT64_MAX} && numbers("trades", 16) == Numbers{top},
            "whole numbers of a trade at their ends");
}

// The three texts of one trade take most of the room for texts.
void long_texts() {
    constexpr std::size_t longest = 163840;
    const auto long_deal = [&](char letter) {
        std::array<std::string, 3> texts;
        for (auto& text : texts) text.assign(longest, letter++);
        return deal(true, start, start, {}, 0, 0, false, 1, 0, texts);
    };
    Rows rows;
    rows.outputs = true;
    for (int i = 0; i < 3; ++i) {
        rows.deals.push_back(deal(true, start, start, {}, 0, 0, false, 1, 0, {"id", "exit", ""}));
        rows.deals.push_back(long_deal('a'));
        rows.deals.push_back(long_deal('d'));
        rows.deals.push_back(long_deal('d'));
        rows.events.push_back(event(1, 0, 0, 0, 0, 0, 1, 1.0, 1, std::string(longest, 'e')));
        rows.notes.push_back({start, 0, std::string(longest, 'n'), 1.0});
        rows.notes.push_back({start, 0, "short", 1.0});
    }
    written(rows);

    // A broken byte becomes three: read from the end of the room while they grow at its front.
    Rows broken;
    broken.deals = {deal(true, start, start, {}, 0, 0, false, 1, 0, {"id", "exit", ""}),
                    deal(true, start, start, {}, 0, 0, false, 1, 0,
                         {std::string(longest / 2, '\xff'), "ab\xc3", std::string(longest / 2, '\xfe') + "c"})};
    broken.deals.push_back(broken.deals[1]);
    broken.deals.push_back(broken.deals[1]);
    written(broken);

    // More than the whole room, in one text and in the pieces of two.
    const auto wide = deal(true, start, start, {}, 0, 0, false, 1, 0,
                           {std::string(300000, 'a'), std::string(300000, 'b'), ""});
    for (const std::size_t number : {0, 1, 2}) {
        Directory directory;
        const auto path = directory.file("wide");
        const auto descriptor = blocks(path);
        sink::LineWriter writer(descriptor.sink);
        writer.write_header({false, true, false, 0, 0});
        if (number == 1) write_deal(writer, 0, broken.deals[0]);
        const auto words = refusal(writer, [&](auto& out) {
            if (number == 2) out.write_x({start, 0, 0, 1.0}, std::string(512 * 1024 + 1, 'n'));
            else write_deal(out, number, wide);
        });
        require(words == "report sink texts of one row exceed 512 KiB (1, 0)", "a too long row: " + words);
    }
}

// A block ends with its 4,096th row; one row more begins the next.
void full_blocks() {
    for (const std::size_t count : {4096, 4097}) {
        Rows rows;
        rows.outputs = true;
        rows.points = curve(static_cast<int>(count));
        for (std::size_t i = 0; i < count; ++i) {
            const auto bar = static_cast<std::int32_t>(i);
            rows.plots.push_back({start + bar * step, start + bar * step + step, {}});
            rows.hashes.push_back(mixed(i));
            rows.notes.push_back({start + bar, bar, "note " + std::to_string(i % 50), bar / 4.0});
            if (i < 1500)
                rows.events.push_back(event(i, 0, bar, start, start, 0, 1, bar / 8.0, mixed(i),
                                            "message " + std::to_string(i)));
            if (i < 800)
                rows.deals.push_back(deal(i % 2 == 0, start + bar, start + bar + 1,
                    {bar / 4.0, bar / 8.0, 1.0, 0.1 * bar, 0.2, 0.3, 0.4, 0.5, 0.6}, bar, bar + 1,
                    false, i, 0, {"entry " + std::to_string(i), "exit", "comment"}));
        }
        const auto file = written(rows).file;
        std::vector<std::size_t> expected{4096};
        if (count > 4096) expected.push_back(count - 4096);
        for (const char* kind : {"equity", "series", "hashes"})
            require(file.rows(kind) == expected, std::string(kind) + " isn't in blocks of 4,096 rows");
        for (const char* kind : {"trades", "events", "trace"}) {
            const auto each = file.rows(kind);
            require(each.size() > 1 && *std::max_element(each.begin(), each.end()) <= 4096,
                    std::string(kind) + " is in one block, or in a too long one");
        }
    }
}

// A column of more than 512 rows is searched by a part of it. The two lengths
// are those of the reference for the same rows, which tries everything.
void long_columns() {
    Rows rows;
    rows.points = curve(5000);
    const auto file = written(rows).file;
    const std::size_t reference[] = {16875, 3770};
    require(file.rows("equity") == std::vector<std::size_t>{4096, 904}, "the curve isn't in two blocks");
    for (std::size_t i = 0; i < 2; ++i)
        require(file.block("equity", i).length * 100 <= reference[i] * 103,
                "more than 3 % over the reference: " + shape(file.block("equity", i)));

    // Two decimals in the middle, five at the end: the whole column needs five.
    Rows plots;
    plots.outputs = true;
    plots.slots = 1;
    for (std::uint64_t i = 0; i < 4096; ++i)
        plots.plots.push_back({start, start, {i < 3000 ? static_cast<double>(10000 + mixed(i) % 500) / 100.0
                                                      : static_cast<double>(10000000 + mixed(i) % 50000) / 1e5}});
    const auto mended = written(plots).file;
    require(mended.block("series").columns[3].k == 5, "decimals behind the middle: " + shape(mended.block("series")));
}

void plotted_values() {
    for (const std::size_t slots : {0, 300, 16377}) {
        Rows rows;
        rows.outputs = true;
        rows.slots = slots;
        rows.points = curve(250);
        for (std::size_t i = 0; i < (slots == 16377 ? 3u : 250u); ++i) {
            rows.plots.push_back({start, start, {}});
            for (std::size_t slot = 0; slot < slots; ++slot)
                rows.plots.back().values.push_back(static_cast<double>(mixed(i + slot) % 1000) / 10.0);
            rows.hashes.push_back(i);
        }
        written(rows);
    }
    Directory directory;
    const auto path = directory.file("wide");
    const auto descriptor = blocks(path);
    sink::LineWriter writer(descriptor.sink);
    const auto words = refusal(writer, [](auto& out) { out.write_header({true, false, false, 16378, 0}); });
    require(words.find("16378 plotted values") != std::string::npos
                && words.find("16377 at most; the text form, version 1, takes more") != std::string::npos
                && ::access(path.c_str(), F_OK) != 0, "a too wide run: " + words);
}

// The constants take the room in which the rows of the series wait.
void constants_between_rows() {
    Directory directory;
    const auto text = directory.file("lines"), path = directory.file("blocks");
    const pf_report_sink_v1 old{sizeof old, 1, text.c_str(), nullptr, nullptr};
    const auto descriptor = blocks(path);
    for (const auto* form : {&old, &descriptor.sink}) {
        sink::LineWriter writer(*form);
        writer.write_header({true, false, false, 2, 3});
        const double constants[] = {1.5, none, -7.25};
        for (std::int64_t row = 0; row < 6; ++row) {
            if (row == 3) writer.write_k_from(values_of(constants), 3);
            const double values[] = {static_cast<double>(row) / 4.0, 100.0 - static_cast<double>(row)};
            writer.write_o_from(row, start + row * step, start + row * step + step, values_of(values), 2);
        }
        writer.write_trailer();
    }
    const auto bytes = bytes_of(path);
    const auto file = result_file::read(bytes);
    result_file::need_same_rows(bytes_of(text), file);
    require(file.rows("series") == std::vector<std::size_t>{3, 3}, "the constants stand in the middle of a block");
}

// What stops the lines stops the blocks, with the same words, code and errno.
void same_refusals() {
    using Act = std::function<void(sink::LineWriter&)>;
    const sink::RecordSet all{true, true, true, 1, 1};
    const pf_equity_point_t point{start, 1.0, 0.0};
    const double numbers[] = {1.0, 2.0};
    const auto values = values_of(numbers);
    const auto open = [&](sink::LineWriter& out) { out.write_header(all); };
    const struct { const char* what; Act act; } acts[] = {
        {"a row before the head", [&](auto& out) { out.write_e(point); }},
        {"an end before the head", [&](auto& out) { out.write_trailer(); }},
        {"a stop before the head", [&](auto& out) { out.abandon(); }},
        {"a second head", [&](auto& out) { open(out); open(out); }},
        {"fewer than no plotted values", [&](auto& out) { out.write_header({true, false, false, -1, 0}); }},
        {"fewer than no constants", [&](auto& out) { out.write_header({true, false, false, 0, -1}); }},
        {"a time that goes back", [&](auto& out) { open(out); out.write_e(point); out.write_e({start - 1, 1.0, 0.0}); }},
        {"a trade with the wrong number", [&](auto& out) { open(out); out.write_t(2, {}, 0, 0, "", "", ""); }},
        {"a bar with the wrong number", [&](auto& out) { open(out); out.write_o_from(1, 0, 0, values, 1); }},
        {"a bar with too many values", [&](auto& out) { open(out); out.write_o_from(0, 0, 0, values, 2); }},
        {"a bar without its values", [&](auto& out) { open(out); out.write_o_from(0, 0, 0, nullptr, 1); }},
        {"constants twice", [&](auto& out) { open(out); out.write_k_from(values, 1); out.write_k_from(values, 1); }},
        {"a table that the head doesn't name",
         [&](auto& out) { out.write_header({false, false, false, 0, 0}); out.write_h(1); }},
        {"a row behind the end", [&](auto& out) { open(out); out.write_trailer(); out.write_e(point); }},
        {"a row after a stop", [&](auto& out) { open(out); out.abandon(); out.write_e(point); }},
        {"a companion", [&](auto& out) { open(out); out.begin_companion("{}"); }},
    };
    for (const auto& [what, act] : acts) {
        Directory directory;
        const auto text = directory.file("lines"), path = directory.file("blocks");
        const pf_report_sink_v1 old{sizeof old, 1, text.c_str(), nullptr, nullptr};
        const auto descriptor = blocks(path);
        sink::LineWriter lines(old), writer(descriptor.sink);
        const auto want = refusal(lines, act), got = refusal(writer, act);
        require(want == got && want != "accepted", std::string(what) + ": " + got + " instead of " + want);
        require(refusal(writer, [&](auto& out) { out.write_e(point); }).find("not accepting") != std::string::npos,
                std::string(what) + ": the writer goes on");
    }
    // A name of 1 MiB, and a folder that isn't there.
    const std::string name(1024 * 1024, 'n');
    Directory directory;
    const auto path = directory.file("name"), lost = directory.path + "/missing/file";
    for (const auto& [file, id] : {std::pair{path, name.c_str()}, std::pair{lost, "name"}}) {
        const pf_report_sink_v1 old{sizeof old, 1, file.c_str(), id, nullptr};
        const auto descriptor = blocks(file, id);
        sink::LineWriter lines(old), writer(descriptor.sink);
        const auto want = refusal(lines, open), got = refusal(writer, open);
        require(want == got && want != "accepted", got + " instead of " + want);
    }
}

void full_disk_and_closed_peer() {
    const sink::RecordSet hashes{false, false, true, 0, 0};
    const auto at_the_end = [&](sink::LineWriter& out) { out.write_header(hashes); out.write_h(1); out.write_trailer(); };
    const auto on_the_way = [&](sink::LineWriter& out) {
        out.write_header(hashes);
        for (std::uint64_t i = 0; i < 1000000; ++i) out.write_h(mixed(i));
    };
    const std::string end("end\0\0\0\0\0", 8);
    for (const bool early : {false, true}) {
        Directory directory;
        const auto text = directory.file("lines"), path = directory.file("blocks");
        const pf_report_sink_v1 old{sizeof old, 1, text.c_str(), nullptr, nullptr};
        const auto descriptor = blocks(path);
        sink::LineWriter lines(old), writer(descriptor.sink);
        std::string want, got;
        {
            FileSizeLimit limit(early ? 0 : 100 * 1024);
            want = early ? refusal(lines, at_the_end) : refusal(lines, on_the_way);
            got = early ? refusal(writer, at_the_end) : refusal(writer, on_the_way);
        }
        require(want == got && want.find("write failed") != std::string::npos, "a full disk: " + got);
        require(!writer.diagnostics().complete && bytes_of(path).find(end) == std::string::npos,
                "a file on a full disk has an end");
    }
    for (const auto& act : {std::function<void(sink::LineWriter&)>(at_the_end),
                            std::function<void(sink::LineWriter&)>(on_the_way)}) {
        Socket first, second;
        const pf_report_sink_fd_v1 old{sizeof old, 1, first.writer.value, nullptr};
        const pf_report_sink_fd_blocks_v1 descriptor{{sizeof descriptor, 2, second.writer.value, nullptr}, nullptr, 0, 0};
        sink::LineWriter lines(old), writer(descriptor.sink);
        first.close_peer();
        second.close_peer();
        const auto want = refusal(lines, act), got = refusal(writer, act);
        require(want == got && want != "accepted" && !writer.diagnostics().complete, "a closed peer: " + got);
        require(::fcntl(second.writer.value, F_GETFD) >= 0, "the writer closed a stream that isn't its own");
    }
}

// A pipe gets the same bytes as a file.
void stream() {
    Rows rows;
    rows.points = curve(1000);
    rows.deals = {deal(true, start, start, {}, 0, 0, false, 1, 0, {"id", "exit", ""})};
    int ends[2];
    require(::pipe(ends) == 0, "make a pipe");
    cr150_w1::Fd reader(ends[0]), writer(ends[1]);
    const pf_report_sink_fd_blocks_v1 descriptor{{sizeof descriptor, 2, writer.value, nullptr}, nullptr, 0, 0};
    {
        sink::LineWriter out(descriptor.sink);
        write(out, rows);
    }
    writer.reset();
    std::string got;
    char part[4096];
    for (ssize_t count; (count = ::read(reader.value, part, sizeof part)) > 0;)
        got.append(part, static_cast<std::size_t>(count));
    require(got == alone(rows).bytes, "a stream gets other bytes than a file");
}

// A run that is stopped keeps its rows in whole blocks, without an end.
void stopped() {
    Directory directory;
    const auto path = directory.file("stopped");
    const auto descriptor = blocks(path);
    sink::LineWriter writer(descriptor.sink);
    writer.write_header({false, false, false, 0, 0});
    for (const auto& point : curve(5000)) writer.write_e(point);
    writer.abandon();
    const auto file = result_file::read(bytes_of(path));
    require(file.sum.empty() && file.rows("equity") == std::vector<std::size_t>{4096, 904}
                && !writer.diagnostics().complete, "a stopped run has an end, or lost rows");
}
} // namespace

int main() {
    const struct { const char* name; void (*run)(); } cases[] = {
        {"reference bytes", reference_bytes}, {"head", head}, {"nothing", nothing}, {"encodings", encodings},
        {"equity as a sum", equity_as_a_sum}, {"edges", edges}, {"long texts", long_texts},
        {"full blocks", full_blocks}, {"long columns", long_columns}, {"plotted values", plotted_values},
        {"constants between rows", constants_between_rows}, {"same refusals", same_refusals},
        {"full disk and closed peer", full_disk_and_closed_peer},
        {"stream", stream}, {"stopped", stopped},
    };
    int failed = 0;
    for (const auto& [name, run] : cases) {
        try {
            run();
        } catch (const std::exception& error) {
            ++failed;
            std::fprintf(stderr, "%s: %s\n", name, error.what());
        }
    }
    if (!failed) std::printf("report sink blocks: %zu cases passed\n", std::size(cases));
    return failed ? 1 : 0;
}
