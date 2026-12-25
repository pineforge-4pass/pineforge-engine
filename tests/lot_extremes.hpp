#pragma once

#include <pineforge/native_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace lot_extremes {

struct Point { double price, rate = 1.0; };
using Path = std::vector<Point>;
struct Slice { double entry, signed_units, fee; };
struct Extremes { double runup = 0, drawdown = 0; };

// Each look counts at its own exchange rate (docs/order-machine.md, "The
// report"). Of the fees only the entry's counts, and native open lots are
// gross (docs/pages/native-engine.md).
// One point is worth one unit of money in these runs.
inline Extremes calculate(const Path& path, std::size_t first, Slice lot) {
    Extremes best;
    for (auto i = first; i < path.size(); ++i) {
        const double result = (path[i].price - lot.entry) * lot.signed_units * path[i].rate - lot.fee;
        best.runup = std::max(best.runup, result);
        best.drawdown = std::max(best.drawdown, -result);
    }
    return best;
}

inline bool check(const std::string& row, const Path& path, std::size_t first,
                  Slice lot, Extremes got, double precision = 1e-12) {
    const auto want = calculate(path, first, lot);
    const auto agrees = [=](double actual, double expected) {
        return std::abs(actual - expected) <= precision * std::max({1.0, lot.fee, expected});
    };
    if (agrees(got.runup, want.runup) && agrees(got.drawdown, want.drawdown)) return true;
    std::fprintf(stderr, "%s: max_runup expected %.17g got %.17g; max_drawdown expected %.17g got %.17g;"
                 " entry %.17g units %.17g fee %.17g; prices@rate:",
                 row.c_str(), want.runup, got.runup, want.drawdown, got.drawdown,
                 lot.entry, lot.signed_units, lot.fee);
    for (auto i = first; i < path.size(); ++i)
        std::fprintf(stderr, " %.17g@%.17g", path[i].price, path[i].rate);
    std::fputc('\n', stderr);
    return false;
}

// Follows a native run by its events and compares each lot with what it has
// seen: an open one at every look, a closed trade at the first look behind it.
// A driver row announces the destination. Fills on the way come before
// arrival. A partial close ends only that slice's walk, not the lot's.
class NativeWalk {
public:
    explicit NativeWalk(std::string run) : run_(std::move(run)) {}

    // `arrived` is false where the program is called on a fill: the lots see the
    // announced price only behind the fills there. The first look that fails
    // says why, and the ones behind it compare nothing more.
    bool look(const pineforge::NativeStrategyHost& host, bool arrived = true) {
        using Fill = pineforge::native_order::ExecutionAppliedEvent;
        if (!ok_) return false;
        ++looks_;
        const auto total = host.closed_trade_count();
        for (const auto& event : host.native_events(read_)) {
            read_ = event.ordinal;
            if (event.driver) {
                arrive();
                destination_ = event.driver->raw_price;
            }
            const auto* fill = event.command ? std::get_if<Fill>(&*event.command) : nullptr;
            if (!fill) continue;
            path_.push_back({fill->resolved_price});
            if (fill->opened_lot_incarnation) opened_[fill->opened_lot_incarnation] = path_.size() - 1;
            if (!fill->closed_trade_count) continue;
            if (fill->first_trade_index != closed_ || fill->closed_trade_count > total - closed_) {
                std::fprintf(stderr, "%s NOT COMPARED: expected trade %zu of %zu, fill names %zu + %zu\n",
                             run_.c_str(), closed_, total, fill->first_trade_index, fill->closed_trade_count);
                return ok_ = false;
            }
            const auto end = closed_ + fill->closed_trade_count;
            for (; closed_ < end; ++closed_) {
                const auto t = host.closed_trade(closed_);
                compare("trade", closed_, t.entry_incarnation, t.is_long ? t.qty : -t.qty,
                        t.entry_commission, {t.max_runup, t.max_drawdown});
            }
        }
        if (arrived) arrive();
        if (path_.empty() || closed_ != total) {
            std::fprintf(stderr, "%s NOT COMPARED: %zu prices, fills closed %zu trades, ledger has %zu\n",
                         run_.c_str(), path_.size(), closed_, total);
            return ok_ = false;
        }
        for (const auto& lot : host.native_open_lots(std::numeric_limits<double>::quiet_NaN()))
            compare("open", lot.ordinal, lot.entry_incarnation, lot.signed_units, 0,
                    {lot.favorable_excursion, lot.adverse_excursion});
        return ok_;
    }

private:
    void arrive() {
        if (destination_) path_.push_back({*destination_});
        destination_.reset();
    }

    void compare(const char* kind, std::size_t number, std::uint64_t id, double units,
                 double fee, Extremes got) {
        const auto row = run_ + " look " + std::to_string(looks_) + " " + kind + " " + std::to_string(number);
        const auto start = opened_.find(id);
        if (start == opened_.end()) {
            std::fprintf(stderr, "%s NOT COMPARED: lot %llu missing from %zu openings\n",
                         row.c_str(), static_cast<unsigned long long>(id), opened_.size());
            ok_ = false;
        } else {
            const auto first = start->second;
            if (!check(row, path_, first, {path_[first].price, units, fee}, got)) ok_ = false;
        }
    }

    std::string run_;
    Path path_;
    std::optional<double> destination_; // announced and not reached yet
    std::unordered_map<std::uint64_t, std::size_t> opened_; // where each lot's path begins
    std::uint64_t read_ = 0; // the last event
    std::size_t closed_ = 0, looks_ = 0;
    bool ok_ = true;
};

}  // namespace lot_extremes
