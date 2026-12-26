// Reads a price file as the count of rows ahead of a run with a report window does, and prints its bars or says why
// it is refused. test_open_quote_planner.py asks this and the runner about the same files.
#include "../src/selected_capacity_csv_reader.hpp"

#include <fstream>
#include <iostream>

int main(int argc, char** argv) {
    namespace sc = pineforge::detail::selected_capacity;
    if (argc != 2) return 2;
    std::ifstream file(argv[1], std::ios::binary);
    sc::CsvReader reader(file);
    auto read = reader.read_header();
    while (read.status == sc::CsvStatus::Ok) {
        read = reader.next();
        const auto& bar = read.bar;
        if (read.status == sc::CsvStatus::Ok)
            std::cout << bar.open << ' ' << bar.high << ' ' << bar.low << ' ' << bar.close << ' ' << bar.volume << ' '
                      << bar.timestamp << '\n';
    }
    if (read.status == sc::CsvStatus::End) return 0;
    std::cerr << read.message << '\n';
    return 1;
}
