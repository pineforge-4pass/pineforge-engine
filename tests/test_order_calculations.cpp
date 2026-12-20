#include "order_calculations_compare.hpp"

namespace {
// test_order_calculations_private.cpp plays more programs of these shapes
// from tests/fixtures/order_calculations/programs.tsv.
const Program programs[] = {
// Made-up programs without an account; every expected field is worked out by hand.
#include "order_calculation_programs.inc"
// Programs with an account.
#include "order_money_programs.inc"
};

bool table(std::istream& input, const std::string& path, const char* output) {
    const std::string header = "set\ttest\tn\tcap\torders on close\tids before\tbars\tcalls\tfills"
                               "\tcalculations\tposition at each close";
    std::string line;
    const auto read_line = [&] {
        if (!std::getline(input, line)) return false;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        return true;
    };
    read_line();
    const auto fields = split(line, '\t');
    const bool with_trades = fields.back() == "trades";
    const auto prefix = with_trades ? line.substr(0, line.rfind('\t')) : line;
    const bool extended = prefix == std::string(money_header) + money_columns;
    const bool with_money = extended || prefix == money_header;
    if (!with_money && line != header) {
        std::cout << (line.empty() ? "NOT COMPARED " : "FAIL ") << path
                  << ":1: expected plain or money header '" << header
                  << "', got '" << line << "'\n";
        return false;
    }
    Counts counts;
    if (!counts.load_ceiling(path)) return false;
    while (read_line()) {
        ++counts.read;
        const auto row = split(line, '\t');
        const auto label = recording_name(row, counts.read + 1);
        const auto where = path + ":" + std::to_string(counts.read + 1);
        trade_print::Row print("test_order_calculations", path, "machine", counts.read + 1, &row, output);
        try {
            check_fields(row, fields);
            if (row[1] != "fit" && row[1] != "blind" && row[1] != "recorded")
                invalid("fit, blind or recorded", row[1]);
            number<std::size_t>(row[2]);
            auto program = with_money
                ? Program{row[3], row[4], row[5], row[6], row[7], row[8], row[9], row[10], row[11], row[15]}
                : Program{row[3], row[4], row[5], row[6], row[7], row[8], row[9], row[10]};
            if (extended) program.money.read(row, program.closes());
            counts.compare(program, path, label, print, with_trades ? row.back() : "");
        } catch (const InvalidRecording& error) {
            print.error(error.what());
            counts.not_compared(where, label, error.what());
        } catch (const std::exception& error) {
            print.grade = "different";
            print.error(error.what());
            counts.failed(where, label, error);
        }
    }
    if (input.bad() || !input.eof() || !counts.read) {
        std::cout << "NOT COMPARED " << path << ": expected complete nonempty table, got "
                  << counts.read << " rows, read error=" << (input.bad() || !input.eof()) << '\n';
        return false;
    }
    return counts.print(path, with_money, with_trades);
}
} // namespace

int main(int argc, char** argv) {
    if (argc == 1) {
        const bool played = compare_programs(programs, "calculations", "test_order_calculations");
        std::istringstream sample(money_example);
        const bool money = table(sample, "money calculations", trade_print::output());
        std::istringstream trades(money_trade_example);
        const bool settlements = table(trades, "money settlements", trade_print::output());
        const bool outcomes = check_money_outcomes([](std::istream& input, const std::string& name) {
            return table(input, name, nullptr);
        });
        return played && money && settlements && outcomes ? 0 : 1;
    }
    bool good = true;
    for (int i = 1; i < argc; ++i) {
        std::ifstream input(argv[i]);
        if (!table(input, argv[i], trade_print::output())) good = false;
    }
    return good ? 0 : 1;
}
