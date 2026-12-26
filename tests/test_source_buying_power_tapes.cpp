#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <limits>
#include <map>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

using namespace pineforge;

namespace {

int passed = 0;
int failed = 0;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();
using Row = std::tuple<std::int64_t, bool, std::int64_t, std::int64_t,
                       std::int64_t, std::int64_t, bool>;

void check(bool condition, const char* expression, int line) {
    if (condition) {
        ++passed;
    } else {
        ++failed;
        std::printf("FAIL source buying power:%d %s\n", line, expression);
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

struct Variant {
    const char* name;
    double capital;
    double tick;
    double step;
    bool on_close;
    int pyramiding;
    bool held_long;
    double held_quantity;
    std::int64_t held_signal;
    std::int64_t entry_signal;
    std::int64_t next_signal;
    std::int64_t close_signal;
    bool bracket;
    bool paired_close;
    std::size_t trades;
};

// The cases: the money, what is held before, the times of the calls and the bracket's levels.
#include "fixtures/source_buying_power/variants.hpp"

std::vector<std::string> fields(const std::string& line) {
    std::vector<std::string> result;
    std::string field;
    bool quoted = false;
    for (const char character : line) {
        if (character == '"') quoted = !quoted;
        else if (character == ',' && !quoted) {
            result.push_back(field);
            field.clear();
        } else if (character != '\r') field += character;
    }
    result.push_back(field);
    return result;
}

std::int64_t timestamp(const std::string& text) {
    std::tm calendar{};
    std::istringstream stream(text);
    stream >> std::get_time(&calendar, "%Y-%m-%d %H:%M");
    CHECK(!stream.fail());
    return static_cast<std::int64_t>(timegm(&calendar)) * 1000 - 8 * 3600000LL;
}

std::int64_t quantize(double value, double step) {
    return static_cast<std::int64_t>(std::llround(value / step));
}

std::vector<Row> expected(const Variant& variant) {
    const std::string path = std::string(PINEFORGE_BUYING_POWER_FIXTURE_DIR)
        + "/" + variant.name + "/tv_trades.csv";
    std::ifstream stream(path);
    CHECK(stream.good());
    std::string line;
    std::getline(stream, line);
    std::map<int, std::vector<std::string>> entries;
    std::map<int, std::vector<std::string>> exits;
    while (std::getline(stream, line)) {
        const auto record = fields(line);
        if (record.size() < 8) continue;
        if (record[1].find("Entry") == 0) entries[std::stoi(record[0])] = record;
        if (record[1].find("Exit") == 0) exits[std::stoi(record[0])] = record;
    }
    std::vector<Row> result;
    for (const auto& entry : entries) {
        const auto exit = exits.find(entry.first);
        CHECK(exit != exits.end());
        if (exit == exits.end()) continue;
        const auto& opened = entry.second;
        const auto& closed = exit->second;
        result.emplace_back(timestamp(opened[2]), opened[1] == "Entry long",
            quantize(std::stod(opened[4]), variant.tick),
            quantize(std::stod(opened[5]), variant.step), timestamp(closed[2]),
            quantize(std::stod(closed[4]), variant.tick), closed[3] == "Margin call");
    }
    std::sort(result.begin(), result.end());
    return result;
}

std::vector<Bar> feed(const Variant& variant) {
    const std::string path = std::string(PINEFORGE_BUYING_POWER_FIXTURE_DIR)
        + "/" + variant.name + "/bars.csv";
    std::ifstream stream(path);
    CHECK(stream.good());
    std::string line;
    std::getline(stream, line);
    std::vector<Bar> result;
    while (std::getline(stream, line)) {
        const auto record = fields(line);
        if (record.size() < 6) continue;
        Bar bar{};
        bar.timestamp = std::stoll(record[0]);
        bar.open = std::stod(record[1]);
        bar.high = std::stod(record[2]);
        bar.low = std::stod(record[3]);
        bar.close = std::stod(record[4]);
        bar.volume = std::stod(record[5]);
        result.push_back(bar);
    }
    return result;
}

class BuyingPowerHost final : public source::PineStrategyHost {
public:
    explicit BuyingPowerHost(const Variant& variant) : variant_(variant) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config{};
        config.initial_capital = variant.capital;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100.0;
        config.margin_long = 100.0;
        config.margin_short = 100.0;
        config.process_orders_on_close = variant.on_close;
        config.pyramiding = variant.pyramiding;
        configure_pine_strategy(config);
        set_syminfo_metadata("qty_step", variant.step);
        syminfo_mintick_ = variant.tick;
    }

    void on_source_bar(const Bar& bar) override {
        if (variant_.held_quantity > 0.0 && bar.timestamp == variant_.held_signal)
            strategy_entry("held", variant_.held_long, missing, missing,
                           variant_.held_quantity);
        if (bar.timestamp == variant_.entry_signal) {
            strategy_entry("reverse", variant_.held_quantity == 0.0 || !variant_.held_long);
            if (variant_.bracket)
                strategy_exit("bracket", "reverse", bracket_limit, bracket_stop);
            if (variant_.paired_close) strategy_close("held");
        }
        if (bar.timestamp == variant_.next_signal)
            strategy_entry("reverse-again", true);
        if (bar.timestamp == variant_.close_signal) strategy_close_all();
    }

private:
    const Variant& variant_;
};

void replay(const Variant& variant) {
    std::printf("-- %s\n", variant.name);
    const auto tape = expected(variant);
    const auto bars = feed(variant);
    CHECK(tape.size() == variant.trades);
    CHECK(!bars.empty());
    if (bars.empty()) return;
    BuyingPowerHost host(variant);
    host.set_trade_start_time(bars.front().timestamp);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);
    CHECK(host.last_error().empty());
    std::vector<Row> actual;
    for (int index = 0; index < host.trade_count(); ++index) {
        const auto& trade = host.get_trade(index);
        actual.emplace_back(trade.entry_time, trade.is_long,
            quantize(trade.entry_price, variant.tick), quantize(trade.qty, variant.step),
            trade.exit_time, quantize(trade.exit_price, variant.tick),
            trade.exit_comment == "Margin call");
    }
    std::sort(actual.begin(), actual.end());
    CHECK(actual == tape);
    if (actual != tape)
        std::printf("  actual rows=%zu expected rows=%zu\n", actual.size(), tape.size());
}

}

// The variants whose fixture dirs the private-fixture PR removes
// (tests/fixtures/source_buying_power/{flat-under,flat-equal,pooc-under,
// pooc-equal,whole-under,whole-equal}). With the fixtures present the
// default run replays the distributed variants and --private-only replays
// these, for the pinned row; on the fixture-less tree neither runs -- the
// row is a pinned SKIP placeholder (tests/CMakeLists.txt).
bool private_variant(const std::string& name) {
    const char* const names[] = {"flat-under", "flat-equal", "pooc-under",
                                 "pooc-equal", "whole-under", "whole-equal"};
    for (const char* candidate : names)
        if (name == candidate) return true;
    return false;
}

int main(int argc, char** argv) {
    const bool private_only = argc == 2 && std::string(argv[1]) == "--private-only";
    if (argc > 1 && !private_only) return 2;
    for (const auto& variant : variants)
        if (private_variant(variant.name) == private_only) replay(variant);
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
