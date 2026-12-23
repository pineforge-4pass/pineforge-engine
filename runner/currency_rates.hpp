// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace pineforge::runner {

// What one unit of `from` is worth in `to`, each rate from its time on.
struct CurrencyPair {
    std::string from, to;
    std::vector<std::int64_t> times;
    std::vector<double> rates;
};

// Reads the list `currency_rates`. docker/run_json.py reads the same form.
template<class Json>
std::vector<CurrencyPair> currency_pairs(const Json& list) {
    using Kind = typename Json::Kind;
    const auto need = [](bool holds) {
        if (!holds) throw std::runtime_error("another form");
    };
    std::vector<CurrencyPair> pairs;
    try {
        need(list.kind == Kind::Array);
        for (const auto& row : list.items) {
            const auto& from = row.at("from");
            const auto& to = row.at("to");
            const auto& times = row.at("times");
            const auto& rates = row.at("rates");
            need(from.kind == Kind::String && to.kind == Kind::String && times.kind == Kind::Array &&
                 rates.kind == Kind::Array && times.items.size() == rates.items.size());
            CurrencyPair pair{from.value, to.value, {}, {}};
            for (const auto& item : times.items) {
                std::int64_t time = 0;
                const char* end = item.value.data() + item.value.size();
                const auto read = std::from_chars(item.value.data(), end, time);
                need(item.kind == Kind::Number && read.ec == std::errc{} && read.ptr == end);
                pair.times.push_back(time);
            }
            for (const auto& item : rates.items) {
                const double rate = std::strtod(item.value.c_str(), nullptr);
                need(item.kind == Kind::Number && std::isfinite(rate));
                pair.rates.push_back(rate);
            }
            pairs.push_back(std::move(pair));
        }
    } catch (const std::runtime_error&) {
        throw std::runtime_error(
            "currency_rates must be a list of pairs, each {\"from\": \"EUR\", \"to\": \"JPY\", "
            "\"times\": [unix ms, ...], \"rates\": [number, ...]} with one rate for each time");
    }
    return pairs;
}

} // namespace pineforge::runner
