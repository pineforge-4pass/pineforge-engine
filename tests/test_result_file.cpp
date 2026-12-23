// SPDX-License-Identifier: Apache-2.0
// The reader in C of a run's result file, used from C++ as a program would use it. Each file lies in memory of exactly
// its size, so that a sanitizer sees every byte that is read outside of it.
//
// With --print the program answers each file on its input, its size in front of it, with the line that
// test_result_file_c.c prints. test_result_file_readers.py gives it the files with a fault.
#include <pineforge/result_file.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

extern "C" void print_result_file(const void* data, std::size_t size);

namespace {
using Bytes = std::vector<unsigned char>;

void require(bool ok, const std::string& why) {
    if (!ok) throw std::runtime_error(why);
}

Bytes stored(const std::string& name) {
    std::ifstream file(std::string(PINEFORGE_RESULT_FILES) + "/" + name, std::ios::binary);
    require(file.is_open(), "there is no file " + name);
    const std::string bytes{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    return Bytes(bytes.begin(), bytes.end());
}

pf_result_file_t opened(const Bytes& data) {
    pf_result_file_t file{};
    const std::int32_t number = pf_result_open(&file, data.data(), data.size());
    require(number == PF_RESULT_OK && file.fault.at == data.size(), file.fault.what);
    return file;
}

pf_result_column_t column(const pf_result_file_t& file, const char* table, const char* name) {
    pf_result_column_t found{};
    require(pf_result_find_column(&file, table, name, &found) == 1, std::string("no column ") + table + "." + name);
    return found;
}

// A text of the head without its escapes.
std::string copied(pf_result_text_t text) {
    char out[64] = {};
    const std::size_t size = pf_result_copy_text(text, out, sizeof out);
    require(size < sizeof out, "a text that is too long for this test");
    return std::string(out, size);
}

std::string plain(pf_result_text_t text) { return std::string(text.data, text.size); }

void a_run() {
    const Bytes data = stored("small.pfr");
    const pf_result_file_t file = opened(data);
    require(copied(file.engine) == "2.0.0", "the engine");
    require(copied(file.run_id) == "a \"name\"\nwith \u00fc and \x01", "the run's id");
    require(plain(file.origin).rfind("{\"codegen\":{\"version\":\"2.0.0\"", 0) == 0 && plain(file.origin).back() == '}',
            "the origin");
    require(file.report.data == nullptr, "a report that the file doesn't have");
    require(std::strlen(file.sha256) == 64, "the check sum");

    const pf_result_table_t* const trades = pf_result_find_table(&file, "trades");
    require(trades != nullptr && trades->known && trades->rows == 2 && trades->columns == 21, "the table of the trades");
    require(pf_result_find_table(&file, "events") == nullptr, "a table that the run doesn't have");
    pf_result_block_t block{};
    require(pf_result_next_rows(&file, "trades", &block) == 1 && block.rows == 2, "the block of the trades");

    std::int64_t times[2] = {};
    std::uint64_t open[2] = {};
    double pnl[2] = {};
    pf_result_text_t texts[3] = {};
    std::uint32_t numbers[2] = {};
    const pf_result_column_t time = column(file, "trades", "entry_time");
    const pf_result_column_t money = column(file, "trades", "pnl");
    const pf_result_column_t mark = column(file, "trades", "open_at_end");
    const pf_result_column_t remark = column(file, "trades", "exit_comment");
    require(money.number == 7 && money.type == PF_RESULT_F64 && money.optional && money.suffix < 0
                && copied(money.unit) == "account_ccy",
            "what the head says about pnl");
    require(pf_result_read_i64(&file, &block, &time, times) && times[0] == 1700004500000 && times[1] == 1700009000000,
            "the times");
    require(pf_result_read_f64(&file, &block, &money, pnl) && pnl[0] == 0x1.15844d013a92ap+2
                && pnl[1] == -0x1.4726d04e618cfp-4,
            "the profits");
    require(pf_result_read_u64(&file, &block, &mark, open) && open[0] == 0 && open[1] == 1, "the open trade");
    require(pf_result_read_text(&file, &block, &remark, texts, numbers) && plain(texts[numbers[0]]).empty()
                && plain(texts[numbers[1]]) == "a remark, \u00fc",
            "the remarks");

    const pf_result_column_t equity = column(file, "equity", "equity");
    require(!pf_result_read_i64(&file, &block, &money, times) && !pf_result_read_f64(&file, &block, &time, pnl)
                && !pf_result_read_u64(&file, &block, &time, open)
                && !pf_result_read_text(&file, &block, &money, texts, numbers),
            "a column read as another type");
    require(!pf_result_read_f64(&file, &block, &equity, pnl), "a column of another table");
    require(!pf_result_next_rows(&file, "trades", &block), "a second block of trades");
}

void missing_values() {
    const Bytes data = stored("whole.pfr");
    const pf_result_file_t file = opened(data);
    pf_result_block_t block{};
    require(pf_result_next_rows(&file, "events", &block) == 1 && block.rows == 4, "the block of the events");
    std::int64_t times[4] = {};
    double values[4] = {};
    std::uint64_t patterns[4] = {};
    pf_result_text_t texts[5] = {};
    std::uint32_t numbers[4] = {};
    const pf_result_column_t time = column(file, "events", "bar_close_ms");
    const pf_result_column_t value = column(file, "events", "value");
    const pf_result_column_t message = column(file, "events", "message");
    require(pf_result_read_i64(&file, &block, &time, times) && times[0] == 1700007200000 && times[1] == INT64_MIN,
            "a missing time");
    require(pf_result_read_f64(&file, &block, &value, values), "the values of the events");
    std::memcpy(patterns, values, sizeof patterns);
    require(patterns[0] == 0x7FF8000000000000 && values[1] == 2.5 && patterns[2] == 0x8000000000000000,
            "a missing double, and -0.0");
    require(pf_result_read_text(&file, &block, &message, texts, numbers) && plain(texts[numbers[0]]) == "crossed"
                && numbers[1] == 0 && texts[0].data == nullptr && texts[numbers[2]].data != nullptr
                && texts[numbers[2]].size == 0,
            "a missing text and an empty one");
    require(plain(file.report) == "{\"engine\":\"pineforge\",\"summary\":{\"net_pnl\":12.5}}\n", "the report");
}

// The head gives v once and says that it stands for four columns.
void names_with_a_number() {
    const Bytes data = stored("whole.pfr");
    const pf_result_file_t file = opened(data);
    for (std::uint32_t number = 0; number < 4; ++number) {
        const std::string name = "v" + std::to_string(number);
        const pf_result_column_t named = column(file, "series", name.c_str());
        pf_result_column_t counted{};
        require(pf_result_get_column(&file, "series", 3 + number, &counted) && named.number == 3 + number
                    && counted.number == 3 + number && copied(counted.name) + std::to_string(counted.suffix) == name,
                name);
    }
    pf_result_column_t none{};
    for (const char* const name : {"", "v", "v4", "v00", "v0 ", "V0", "row0"})
        require(!pf_result_find_column(&file, "series", name, &none), std::string("a column with the name ") + name);
    require(!pf_result_get_column(&file, "series", 7, &none) && !pf_result_find_column(&file, "orders", "v0", &none),
            "a column that isn't there");
}

void a_file_that_was_cut_off() {
    const Bytes data = stored("small.pfr");
    pf_result_file_t file = opened(data);
    pf_result_block_t trades{};
    require(pf_result_next_rows(&file, "trades", &trades) == 1, "the block of the trades");
    for (const std::size_t size : {data.size() - 1, static_cast<std::size_t>(trades.at + trades.length - 1)}) {
        const Bytes cut(data.begin(), data.begin() + static_cast<std::ptrdiff_t>(size));
        pf_result_block_t block{};
        require(pf_result_open(&file, cut.data(), cut.size()) == PF_RESULT_CUT && file.fault.number == PF_RESULT_CUT
                    && file.fault.at == size && std::strlen(file.fault.what) > 0,
                "a file that was cut off");
        require(file.tables == 0 && file.engine.data == nullptr && !pf_result_find_table(&file, "equity")
                    && !pf_result_next_rows(&file, "equity", &block),
                "values of a file that isn't whole");
        require(pf_result_open_cut(&file, cut.data(), cut.size()) == PF_RESULT_CUT && file.fault.at == size,
                "the end of a file that was cut off");
        const pf_result_table_t* const there = pf_result_find_table(&file, "trades");
        require(there != nullptr && there->rows == (size > trades.at + trades.length ? 2U : 0U), "the trades of a cut file");
        double equity[3] = {};
        const pf_result_column_t money = column(file, "equity", "equity");
        require(pf_result_next_rows(&file, "equity", &block) == 1 && pf_result_read_f64(&file, &block, &money, equity)
                    && equity[2] == 0x1.38f0c476f2a5ap+13,
                "the account curve of a cut file");
    }
}

void tables_of_a_later_version() {
    const Bytes data = stored("later.pfr");
    const pf_result_file_t file = opened(data);
    const pf_result_table_t* const orders = pf_result_find_table(&file, "orders");
    pf_result_block_t block{};
    pf_result_column_t none{};
    require(file.tables == 3 && orders != nullptr && !orders->known && orders->rows == 12, "a table that isn't known here");
    require(!pf_result_next_rows(&file, "orders", &block) && !pf_result_get_column(&file, "orders", 0, &none),
            "the rows of a table that isn't known here");
}

void a_study_file() {
    const Bytes data = stored("study.warm");
    pf_result_block_t block{};
    pf_result_fault_t fault{};
    std::string seen;
    while (pf_result_next_block(data.data(), data.size(), &block, &fault))
        seen += block.name + std::string(" ") + std::to_string(block.rows) + ", ";
    require(seen == "PFHWARM 3, PFHSTATE 0, PFHWARM 1, ", "the blocks of a study file: " + seen);
    require(fault.number == PF_RESULT_OK && fault.at == data.size(), "the end of a study file");
    pf_result_file_t file{};
    require(pf_result_open(&file, data.data(), data.size()) == PF_RESULT_FRAME && file.fault.at == 0,
            "a study file read as a result file");
}

void copy(const std::string& text, std::size_t room, const std::string& right, std::size_t size) {
    std::string out(room + 1, '?');
    require(pf_result_copy_text({text.data(), text.size()}, &out[0], room) == size, "the length of " + text);
    require(room == 0 ? out == "?" : out.c_str() == right && out.back() == '?', "a copy of " + text);
}

void copies_of_texts() {
    copy(R"(a\"\\\/\b\f\n\r\tz)", 64, "a\"\\/\b\f\n\r\tz", 10);
    copy(R"(\u00fc\u20AC\ud83d\ude00)", 64, "\u00fc\u20ac\U0001f600", 9);
    copy(R"(\ud83d! \ude00 \ud83d\u0041)", 64, "\ufffd! \ufffd \ufffdA", 13);  // halves of characters
    for (const char* const text : {"a\u00fcb", R"(a\u00fcb)"}) {
        copy(text, 5, "a\u00fcb", 4);
        copy(text, 4, "a\u00fc", 4);
        copy(text, 3, "a", 4);  // no half of a character
        copy(text, 1, "", 4);
        copy(text, 0, "", 4);
    }
}

int print_files() {
    std::uint32_t size = 0;
    while (std::fread(&size, sizeof size, 1, stdin) == 1) {
        Bytes data(size);
        if (size > 0 && std::fread(data.data(), 1, size, stdin) != size) return 1;
        print_result_file(data.data(), data.size());
        std::fflush(stdout);
    }
    return 0;
}
} // namespace

int main(int argc, char** argv) try {
    if (argc == 2 && std::strcmp(argv[1], "--print") == 0) return print_files();
    a_run();
    missing_values();
    names_with_a_number();
    a_file_that_was_cut_off();
    tables_of_a_later_version();
    a_study_file();
    copies_of_texts();
    std::cout << "result file: the reader in C gives what the run had\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << "FAIL " << error.what() << '\n';
    return 1;
}
