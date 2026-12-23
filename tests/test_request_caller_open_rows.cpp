// SPDX-License-Identifier: Apache-2.0
// Two tables give out the same request numbers. One has the smallest window,
// the other keeps everything that it can in memory. Both must find the same
// number for every key, walk the keys in the same order and hash alike. A row
// that can still grow stays in memory, so requests in equal steps or in equal
// groups write nothing.
// The small cases also keep a plain list with one entry for each number.
#include <pineforge/source/pine_strategy_host.hpp>

#include <sys/stat.h>
#include <unistd.h>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>

namespace pineforge::source {
struct RequestTextTestAccess {
    using Key = PineStrategyHost::RequestCallerKey;
    struct Host final : PineStrategyHost {
        void on_source_bar(const Bar&) override {}
    };

    // An earlier library does not say how many rows are on disk.
    static constexpr std::size_t unknown = std::numeric_limits<std::size_t>::max();
    template<class Ids>
    static auto on_disk(const Ids& ids, int) -> decltype(ids.rows_on_disk()) { return ids.rows_on_disk(); }
    template<class Ids>
    static std::size_t on_disk(const Ids&, long) { return unknown; }

    // The size of the table's file. It has no name any more, but it is still open.
    static std::size_t file_bytes() {
        std::size_t bytes = 0;
        for (int file = 0; file < 64; ++file) {
            char name[4096];
            const auto link = "/proc/self/fd/" + std::to_string(file);
            const auto length = ::readlink(link.c_str(), name, sizeof name);
            struct stat found {};
            if (length > 0 && ::fstat(file, &found) == 0
                && std::string_view(name, static_cast<std::size_t>(length)).find("pineforge-request-callers")
                       != std::string_view::npos)
                bytes += static_cast<std::size_t>(found.st_size);
        }
        return bytes;
    }

    static constexpr int symbols = 10;
    using Plain = std::tuple<int, std::int64_t, std::int64_t, std::int64_t, std::uint64_t, std::string>;
    static Plain plain(const Key& key) {
        return {key.kind, key.first, key.second, key.third, key.occurrence, std::string(key.text)};
    }

    struct Tables {
        Host small, large;
        const bool listed;
        std::map<Plain, std::uint64_t> list;
        std::size_t asked = 0;
        std::int64_t delivered[symbols] = {};

        Tables(int places, int instances, bool with_list = false) : listed(with_list) {
            for (auto* host : {&small, &large}) {
                for (int i = 0; i < places; ++i) host->pine_security_states_.try_emplace(i);
                host->request_next_runtime_instance_ = 1 + static_cast<std::uint64_t>(instances);
            }
            small.request_caller_ids_.set_limit(2);
            large.request_caller_ids_.set_limit(std::size_t{1} << 20);
        }
        // The two numbers that a chart bar takes for itself. Returns the first.
        std::uint64_t chart_bar() {
            const auto number = small.request_next_caller_;
            small.request_next_caller_ += 2;
            large.request_next_caller_ += 2;
            return number;
        }
        // Only a list tells a key that was asked before. Such a key keeps its number.
        void ask(const Key& key) {
            const auto next = small.request_next_caller_;
            const auto number = small.request_caller_id(key);
            ++asked;
            if (large.request_caller_id(key) != number)
                throw std::runtime_error("another number for request " + std::to_string(asked));
            if (!listed) return;
            if (list.try_emplace(plain(key), next).first->second != number)
                throw std::runtime_error("not the number of the list for request " + std::to_string(asked));
            asked = list.size();
        }
        void deliver(int symbol) {
            const auto slot = delivered[symbol]++;
            ask({3, symbol, slot});
            ask({5, symbol, slot});
        }
        // The finer bars of one place in one chart bar, all in a row.
        void group(int place, int bars) {
            for (int bar = 0; bar < bars; ++bar) ask({5, place, delivered[place]++, 1});
        }
        std::size_t in_memory() const { return small.request_caller_ids_.resident_runs(); }
        std::size_t on_disk() const { return RequestTextTestAccess::on_disk(small.request_caller_ids_, 0); }
        // One row of 64 bytes for each number, in a file that doubles.
        std::size_t bytes_of_single_rows() const {
            std::size_t rows = 1;
            while (rows <= asked) rows *= 2;
            return 64 * rows;
        }
        std::string rows() const {
            const auto disk = on_disk();
            return "rows in memory=" + std::to_string(in_memory()) + " on disk="
                + (disk == unknown ? "unknown" : std::to_string(disk)) + " numbers=" + std::to_string(asked)
                + " file bytes=" + std::to_string(file_bytes());
        }

        static std::uint64_t digest(const Host& host) {
            BrokerStateHashSink sink;
            host.request_caller_ids_.hash(sink);
            return sink.h;
        }
        // The digest takes every row in the order of the walk. A search reads the file for each halving,
        // so only some 300 numbers are searched again, in an odd step that reaches all places in a row.
        void compare() const {
            std::cout << rows() << '\n';
            if (!on_disk()) throw std::runtime_error("NOT COMPARED nothing went to disk");
            compare_numbers();
        }
        void compare_numbers() const {
            const auto& few = small.request_caller_ids_;
            const auto& all = large.request_caller_ids_;
            if (few.size() != asked || all.size() != asked)
                throw std::runtime_error("numbers kept=" + std::to_string(few.size()) + "/"
                                         + std::to_string(all.size()) + " expected " + std::to_string(asked));
            const std::size_t step = (asked / 300) | 1;
            std::size_t walked = 0;
            all.for_each([&](Key key, std::int64_t second, std::uint64_t number) {
                key.second = second;
                if (walked++ % step == 0 && few.find(key) != number)
                    throw std::runtime_error("lost number " + std::to_string(number));
            });
            if (digest(small) != digest(large)) throw std::runtime_error("another order or digest");
            if (!listed) return;
            auto row = list.begin();
            few.for_each([&](Key key, std::int64_t second, std::uint64_t number) {
                key.second = second;
                if (row == list.end() || row->first != plain(key) || row->second != number)
                    throw std::runtime_error("the walk is not the list at number " + std::to_string(number));
                ++row;
            });
            if (row != list.end()) throw std::runtime_error("the walk ends before the list");
        }
    };

    // Every symbol has every bar: two numbers a bar, always the same step apart.
    static void regular() {
        constexpr int bars = 1'000'000;
        Tables tables(symbols, 0);
        for (int bar = 0; bar < bars; ++bar) {
            tables.chart_bar();
            for (int symbol = 0; symbol < symbols; ++symbol) tables.deliver(symbol);
            const auto disk = tables.on_disk();
            if (bar % 1000 == 999 && (tables.in_memory() < 2 * symbols || tables.in_memory() > 2 * symbols + 2
                                      || (disk && disk != unknown)))
                throw std::runtime_error(tables.rows() + " after bar " + std::to_string(bar)
                                         + ", expected 20 to 22 rows in memory and none on disk");
        }
        std::cout << tables.rows() << '\n';
        tables.compare_numbers();
    }

    // Every place has fifteen finer bars on every chart bar.
    static void groups() {
        constexpr int bars = 5'000;
        Tables tables(symbols, 0);
        for (int bar = 0; bar < bars; ++bar) {
            tables.chart_bar();
            for (int place = 0; place < symbols; ++place) tables.group(place, 15);
            const auto disk = tables.on_disk();
            if (bar % 1000 == 999 && (tables.in_memory() != symbols || (disk && disk != unknown)))
                throw std::runtime_error(tables.rows() + " after bar " + std::to_string(bar)
                                         + ", expected 10 rows in memory and none on disk");
        }
        std::cout << tables.rows() << '\n';
        tables.compare_numbers();
    }

    // Now and then a place has fewer finer bars, more of them or none, also on the first chart
    // bar. And another phase reads older slots again, which cuts a row at any place of a group.
    static void uneven_groups() {
        constexpr int bars = 4'000;
        Tables tables(symbols, 0, true);
        for (int bar = 0; bar < bars; ++bar) {
            tables.chart_bar();
            for (int place = 0; place < symbols; ++place)
                tables.group(place, bar % (20 + place) ? 4 + place % 3 : (bar + place) % 11);
            if (bar % 40 != 39) continue;
            const int place = bar / 40 % symbols;
            for (const int back : {0, 7, 101, 1002}) {
                const auto slot = tables.delivered[place] - 1 - back;
                if (slot < 0) continue;
                tables.ask({5, place, slot, 0});
                tables.ask({5, place, slot, 2});
            }
        }
        tables.compare();
    }

    // One symbol leaves out every seventh bar, one starts late, one ends early.
    // Each change breaks the step of all the others too.
    static void irregular() {
        constexpr int bars = 21'000;
        Tables tables(symbols, 0, true);
        for (int bar = 0; bar < bars; ++bar) {
            tables.chart_bar();
            for (int symbol = 0; symbol < symbols; ++symbol) {
                if ((symbol == 3 && bar % 7 == 6) || (symbol == 5 && bar < bars / 3)
                    || (symbol == 7 && bar >= 2 * bars / 3)) continue;
                tables.deliver(symbol);
            }
        }
        tables.compare();
    }

    // Three requests that the script starts while it runs. Now and then a key
    // with a text comes between two slots of a row that can still grow.
    static void runtime() {
        constexpr int bars = 6'000, instances = 3;
        Tables tables(1, instances, true);
        for (int bar = 0; bar < bars; ++bar) {
            const auto body = static_cast<std::int64_t>(tables.chart_bar());
            for (int instance = 1; instance <= instances; ++instance) {
                tables.ask({4, instance, body});
                if (bar % 11 != instance) tables.ask({6, instance, bar});
            }
            if (bar % 211 == 210) {
                const auto text = "TEST:S" + std::to_string(bar);
                for (const int back : {5, 200}) {
                    tables.ask({6, 2, bar - back, 0, 0, text});
                    tables.ask({6, 2, bar - back, 0, 1, std::string_view(text).substr(5)});
                }
            }
        }
        tables.compare();
    }

    // One-minute bars on a chart of hours: all bars of the first symbol in this hour, then those of the
    // next. The chart bar takes two numbers of its own, so each hour closes a row of every symbol.
    template<class Has>
    static void hours(Tables& tables, int count, Has has) {
        for (int hour = 0; hour < count; ++hour) {
            tables.chart_bar();
            for (int symbol = 0; symbol < symbols; ++symbol)
                for (int minute = 0; minute < 60; ++minute)
                    if (has(symbol, hour, minute)) tables.deliver(symbol);
        }
    }
    static bool every_bar(int, int, int) { return true; }

    // A hundred thousand minutes of ten symbols. One row for each number would take 128 MiB.
    static void hourly_size() {
        constexpr std::size_t allowed = 8 * 1024 * 1024;
        Tables tables(symbols, 0);
        for (int hour = 0; hour < 1'667; ++hour) {
            hours(tables, 1, every_bar);
            if (file_bytes() > allowed)
                throw std::runtime_error(tables.rows() + " after hour " + std::to_string(hour) + ", allowed "
                                         + std::to_string(allowed));
        }
        if (!file_bytes()) throw std::runtime_error("NOT COMPARED no file");
        tables.compare();
    }
    static void hourly_order() {
        Tables tables(symbols, 0, true);
        hours(tables, 90, every_bar);
        tables.compare();
    }
    static void hourly_gaps() {
        Tables tables(symbols, 0, true);
        hours(tables, 90, [](int symbol, int hour, int minute) { return (minute + 3 * hour) % (7 + symbol) != 6; });
        tables.compare();
    }
    static void hourly_last_bar() {
        Tables tables(symbols, 0, true);
        hours(tables, 90, [](int symbol, int hour, int minute) { return minute < 59 || (symbol + hour) % 3 != 0; });
        tables.compare();
    }
    static void hourly_one_bar() {
        Tables tables(symbols, 0, true);
        hours(tables, 400, [](int symbol, int hour, int minute) { return minute == 0 || (symbol == 4 && minute < hour % 5); });
        tables.compare();
    }

    // Older slots are read again: in their own phase they keep their number, in another phase they
    // get a new one. The new key lies inside a row that is on disk already.
    static void revised() {
        Tables tables(symbols, 0, true);
        for (int round = 0; round < symbols; ++round) {
            hours(tables, 10, every_bar);
            const int symbol = round % symbols;
            for (std::int64_t slot = round; slot < tables.delivered[symbol]; slot += 397)
                for (const int phase : {0, 2, 1}) tables.ask({5, symbol, slot, phase});
        }
        tables.compare();
    }

    // No two slots follow each other, so every row holds one number only.
    static void single_numbers() {
        Tables tables(symbols, 0, true);
        for (std::int64_t slot = 0; slot < 20'000; slot += 2) {
            tables.chart_bar();
            for (int symbol = 0; symbol < symbols; ++symbol) tables.ask({3, symbol, slot});
        }
        const auto bytes = file_bytes();
        if (bytes > tables.bytes_of_single_rows())
            throw std::runtime_error(tables.rows() + ", allowed " + std::to_string(tables.bytes_of_single_rows()));
        if (!bytes) throw std::runtime_error("NOT COMPARED no file");
        tables.compare();
    }
};
} // namespace pineforge::source

int main(int argc, char** argv) try {
    using Test = pineforge::source::RequestTextTestAccess;
    const std::map<std::string_view, void (*)()> parts{
        {"regular", Test::regular}, {"irregular", Test::irregular}, {"runtime", Test::runtime},
        {"groups", Test::groups}, {"uneven-groups", Test::uneven_groups},
        {"hourly-size", Test::hourly_size}, {"hourly-order", Test::hourly_order},
        {"hourly-gaps", Test::hourly_gaps}, {"hourly-last-bar", Test::hourly_last_bar},
        {"hourly-one-bar", Test::hourly_one_bar}, {"revised", Test::revised},
        {"single-numbers", Test::single_numbers}};
    const auto part = parts.find(argc == 2 ? argv[1] : "");
    if (part == parts.end()) throw std::runtime_error("name one part");
    part->second();
    return 0;
} catch (const std::exception& error) {
    std::cerr << "FAIL " << error.what() << '\n';
    return 1;
}
