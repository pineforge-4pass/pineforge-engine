// SPDX-License-Identifier: Apache-2.0
#include "order_link_replay.hpp"

#include <orders/entries.hpp>

#include <cmath>
#include <iostream>

namespace {
namespace orders = pine::orders;
namespace replay = order_link_replay;

constexpr double capital = 1200, price = 50, lot = 3;
constexpr int percent = static_cast<int>(pineforge::QtyType::PERCENT_OF_EQUITY);
// At 50 per unit, 1200 buys eight lots of three and 1800 buys twelve.
constexpr double full = 24, leveraged = 36;

bool check(const char* name, double units, double expected) {
    if (units == expected) return true;
    std::cerr << "FAIL " << name << ": expected " << expected << " units, got " << units << '\n';
    return false;
}

struct Entry final : replay::FillPlayer {
    using FillPlayer::FillPlayer;
    double per_call = replay::omitted;

    void calculation(std::size_t index, const pineforge::Bar& bar) override {
        FillPlayer::calculation(index, bar);
        if (index != 0) return;
        if (std::isnan(per_call)) strategy_entry("buy", true);
        else strategy_entry("buy", true, replay::omitted, replay::omitted, per_call, {}, {}, 0, percent);
    }
};

bool host_entry(const char* name, double margin, double expected, double per_call = replay::omitted) {
    replay::Program p;
    p.config.initial_capital = capital;
    p.config.margin_long = p.config.margin_short = margin;
    if (std::isnan(per_call)) {
        p.config.default_qty_type = percent;
        p.config.default_qty_value = 150;
    }
    p.price_tick = 1;
    p.quantity_step = lot;
    p.bars = {replay::point(price, replay::interval), replay::point(price, 2 * replay::interval)};
    p.script.resize(p.bars.size());
    try {
        Entry host(p);
        host.per_call = per_call;
        host.play();
        const auto fills = host.fills();
        if (fills.size() != 1) {
            std::cerr << "NOT COMPARED " << name << ": expected one fill, got " << fills.size() << '\n';
            return false;
        }
        return check(name, fills.front().units, expected);
    } catch (const std::exception& error) {
        std::cerr << "NOT COMPARED " << name << ": expected one fill, got " << error.what() << '\n';
        return false;
    }
}

bool assigned_entry() {
    orders::Settings settings{lot, 1, 1};
    settings.size_kind = orders::SizeKind::PercentOfEquity;
    settings.size = 150;
    settings.margin_long = settings.margin_short = 0;
    orders::Desk book({lot, 1}, [](const auto&, auto, auto) { return std::size_t{0}; });
    book.jump(price);
    book.start();
    orders::entry(book, settings, {price, capital, 1, true}, {"buy", orders::om::Side::Buy});
    const auto fills = book.jump(price);
    if (fills.size() != 1) {
        std::cerr << "NOT COMPARED assigned: expected one fill, got " << fills.size() << '\n';
        return false;
    }
    return check("assigned, margins 0", fills.front().steps * lot, full);
}
} // namespace

int main() {
    // With both margins 0, the share limit caps a 150% entry at the 100% size.
    bool ok = host_entry("declared, margins 0", 0, full);
    ok &= assigned_entry();
    ok &= host_entry("per-call, margins 0", 0, full, 150);
    // Rule 20: with both margins 50 the account covers the whole 150%.
    ok &= host_entry("declared, margins 50", 50, leveraged);
    return ok ? 0 : 1;
}
