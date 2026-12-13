// SPDX-License-Identifier: Apache-2.0
// Recorded on TradingView: whole bars, with each execution in order.
#include "order_link_replay.hpp"

#include <deque>
#include <numeric>
#include <optional>
#include <tuple>
#include <variant>

namespace {
using namespace order_link_replay;
namespace native = pineforge::native_order;

const Table tables[] = {
#include "order_link_newer.inc"
};

constexpr double scale = 1000;
constexpr int bar_count = 10;

// Prices on the chart are decimal quotes. Distances, including the
// offset behind a trail's best price, reach the host as counts of ticks.
void prices(Call& call, const std::string& text) {
    const bool exit = call.kind == Kind::Exit;
    for (const auto& term : split(text, '+')) {
        const auto pair = split(term, '=');
        if (pair.size() != 2) invalid("price=value", term);
        const auto& key = pair[0];
        const auto n = number<double>(pair[1]);
        auto set = [&](double& field, double amount) {
            if (!std::isnan(field)) invalid("one value for " + key, text);
            field = amount;
        };
        if (key == "lim") set(call.limit, n / scale);
        else if (key == "stp") set(call.stop, n / scale);
        else if (exit && key == "profit") set(call.profit, n);
        else if (exit && key == "loss") set(call.loss, n);
        else if (exit && key == "start") set(call.trail_price, n / scale);
        else if (exit && key == "start_ticks") set(call.trail_points, n);
        else if (exit && key == "offset") set(call.offset, n);
        else invalid("price or distance", term);
    }
    const bool trail = std::isfinite(call.trail_price) || std::isfinite(call.trail_points);
    if (trail != std::isfinite(call.offset)) invalid("trail start and offset", text);
}

Program read_program(const Words& row) {
    if (row[1] != "fit" && row[1] != "blind") invalid("fit or blind", row[1]);
    if (row[4] != "FIFO" && row[4] != "ANY") throw NotPlayed("unknown close rule: " + row[4]);
    if (row.size() == 13 && row[12] != "next open" && row[12] != "close")
        throw NotPlayed("unknown fill time: " + row[12]);
    Program p;
    p.config.initial_capital = 1e12;
    p.config.pyramiding = number<int>(row[3]);
    p.config.close_entries_rule_any = row[4] == "ANY";
    p.config.process_orders_on_close = row.size() == 13 && row[12] == "close";
    for (auto id : words(row[5])) {
        if (id.empty()) invalid("earlier id", row[5]);
        // In strategy.close_0 the underscore is part of the id.
        const auto end = std::min(id.size(), id.find("strategy.close_"));
        std::replace(id.begin(), id.begin() + end, '_', ' ');
        p.remember(id);
    }
    p.start = p.script.size();
    const auto lists = split(row[6], '|');
    const auto bars = words(row[7]);
    if (lists.size() != bar_count) invalid("ten call lists", row[6]);
    if (bars.size() != bar_count) invalid("ten bars", row[7]);
    Reader reader{};
    for (int i = 0; i < bar_count; ++i) {
        const auto b = split(bars[i], ',');
        if (b.size() != 4) invalid("open,high,low,close", bars[i]);
        const auto quote = [&](int j) { return number<std::int64_t>(b[j]) / scale; };
        p.bars.push_back({quote(0), quote(1), quote(2), quote(3), 1,
                          1'735'689'600'000LL + i * interval});
        auto list = lists[i];
        if (!list.empty() && list.front() == ' ') list.erase(0, 1);
        if (!list.empty() && list.back() == ' ') list.pop_back();
        auto& calls = p.script.emplace_back();
        for (const auto& token : words(list)) {
            const auto at = token.find('=');
            if (!at || at == std::string::npos) invalid("name=call", token);
            calls.push_back(reader.parse(token.substr(at + 1), token.substr(0, at), prices, true));
        }
    }
    p.last_line = reader.last_line;
    p.name_closes("-");
    p.prepend_setup();
    return p;
}

struct Fill {
    int bar;
    std::string name;
    double units, ticks;
    std::string kind;

    bool operator==(const Fill& other) const {
        return bar == other.bar && name == other.name && kind == other.kind &&
               std::abs(units - other.units) < 1e-9 && std::abs(ticks - other.ticks) < 1e-7;
    }

    std::string text() const {
        return std::to_string(bar) + ":" + name + ":" + (units > 0 ? "+" : "") +
               value(units) + "@" + value(ticks) + ":" + kind;
    }
};

struct Tape {
    std::vector<Fill> fills;
    double position = 0;
    bool either = false;

    bool matches(const Tape& other) const {
        return fills == other.fills && std::abs(position - other.position) < 1e-9;
    }

    std::string text() const {
        Words rows;
        for (const auto& fill : fills) rows.push_back(fill.text());
        return order_words::join(rows) + " | position " + value(position);
    }
};

double signed_number(const std::string& text) {
    if (text.empty() || (text.front() != '+' && text.front() != '-')) return number<double>(text);
    return (text.front() == '-' ? -1 : 1) * number<double>(text.substr(1));
}

Tape read_tape(const Words& row) {
    if (row[10] != "-" && row[10] != "either order") invalid("note", row[10]);
    Tape tape;
    tape.either = row[10] == "either order";
    for (const auto& token : words(row[8])) {
        const auto f = split(token, ':');
        if (f.size() != 4 || f[1].empty() ||
            (f[3] != "mkt" && f[3] != "lim" && f[3] != "stp" && f[3] != "sl"))
            invalid("bar:call:units@tick:kind", token);
        const auto bar = number<int>(f[0]);
        const auto trade = split(f[2], '@');
        if (bar >= bar_count || trade.size() != 2 || trade[0].find_first_of("+-") != 0)
            invalid("signed fill on a chart bar", token);
        const auto units = signed_number(trade[0]);
        if (!units) invalid("nonzero fill", token);
        tape.fills.push_back({bar, f[1], units, number<double>(trade[1]), f[3]});
        tape.position += units;
    }
    if (!(std::abs(tape.position - signed_number(row[9])) < 1e-9))
        invalid("position " + value(tape.position) + " from the fills", row[9]);
    return tape;
}

std::string trigger_kind(const native::Trigger& trigger) {
    if (std::holds_alternative<native::Market>(trigger)) return "mkt";
    if (std::holds_alternative<native::Limit>(trigger)) return "lim";
    if (std::holds_alternative<native::StopLimit>(trigger)) return "sl";
    return "stp"; // includes the stop of a trail
}

class FillPlayer final : public Player {
    const Program& p_;
    Tape tape_;
    std::size_t setup_ = 0;
    double held_ = 0;
    std::string problem_;
    std::map<std::uint64_t, std::string> close_names_;

    // close_all takes no comment. A replacement gets a new handle;
    // another call that placed nothing leaves the old name on its fill.
    void observe_close_all(const std::string& name) override {
        for (const auto& row : native_working_requests()) {
            const auto& order = *row.definition;
            if (order.request.label == "__close__" && order.request.comment.empty())
                close_names_.emplace(order.handle.incarnation, name);
        }
    }

    // A trail or an already reached exit can settle as a native market
    // request. Keep the source leg on the fill, including at the close.
    void send_exit(const Call& c, double percent) override {
        strategy_exit_with_leg_comments(c.id, c.from, c.limit, c.stop, c.trail_points,
            c.offset, c.trail_price, percent, c.name, c.qty, c.group, c.profit, c.loss,
            c.name + ":lim", c.name + ":stp", c.name + ":stp");
    }

    std::string source_kind(const native::Request& request, std::string& name) const {
        const auto leg = name.find(':');
        if (leg != std::string::npos) {
            const auto kind = name.substr(leg + 1);
            name.resize(leg);
            return kind;
        }
        // A protective stop beside a trail keeps the common comment.
        // A priced entry or order may have been resubmitted at market.
        for (auto i = sent_bars(); i > p_.start; --i) {
            const auto& calls = p_.script[i - 1];
            for (auto it = calls.rbegin(); it != calls.rend(); ++it) {
                if (it->name != name || it->id != request.label) continue;
                if (it->kind == Kind::Exit && std::isfinite(it->offset)) return "stp";
                if (!std::holds_alternative<native::Market>(request.trigger) ||
                    (it->kind != Kind::Entry && it->kind != Kind::Order))
                    return trigger_kind(request.trigger);
                if (std::isfinite(it->limit)) return std::isfinite(it->stop) ? "sl" : "lim";
                return std::isfinite(it->stop) ? "stp" : "mkt";
            }
        }
        return trigger_kind(request.trigger);
    }

    // One event per execution, even if it closed several lots and opened
    // another. Closed units are unsigned; opened units already have a sign.
    void on_native_applied_event(const native::ExecutionAppliedEvent& event,
                                 const pineforge::NativeDecisionContext&) override {
        const auto& request = event.request();
        const auto units = event.opened_units - std::copysign(event.closed_units, held_);
        held_ += units;
        const int bar = event.interval_index();
        if (setup_ < p_.start) {
            // With orders at the next open the last round trip ends at
            // the first chart open. Do not discard a whole chart bar.
            const auto& call = p_.script[setup_].front();
            if (request.comment != call.name || request.label != call.id ||
                !(std::abs(units - (call.buy ? step : -step)) < 1e-9)) {
                problem_ = "expected setup " + call.id + " " + value(call.buy ? step : -step) +
                           ", got " + request.label + " " + value(units);
            }
            ++setup_;
            return;
        }
        const auto close = close_names_.find(event.handle().incarnation);
        auto name = close == close_names_.end() ?
            p_.label(request.comment, request.label, bar) : close->second;
        const auto kind = source_kind(request, name);
        tape_.fills.push_back({bar - static_cast<int>(p_.start), name, units,
                               event.resolved_price * scale, kind});
    }

public:
    explicit FillPlayer(const Program& p) : Player(p), p_(p) {}

    Tape result() {
        if (!problem_.empty()) throw NotPlayed(problem_);
        if (setup_ != p_.start)
            throw NotPlayed("expected " + std::to_string(p_.start) + " setup fills, got " +
                            std::to_string(setup_));
        if (tape_.fills.empty() && report_trade_count() > static_cast<int>(p_.history))
            throw NotPlayed("expected applied fills for " +
                            std::to_string(report_trade_count() - p_.history) +
                            " trade rows, got none");
        tape_.position = live_position_size();
        return std::move(tape_);
    }
};

// An "either order" note does not permit sorting fills. A reduction
// changes queue places, before the next fill is chosen. The winner can
// change the quantities of later fills or prevent them altogether.
// Walk just those forks, rejecting a path at its first wrong execution.
class Lowerings {
    std::vector<std::vector<std::size_t>> path_;
    std::size_t depth_ = 0;
public:
    template<class T>
    void order(std::vector<T>& survivors) {
        if (survivors.size() < 2) return;
        if (depth_ == path_.size()) {
            auto& indices = path_.emplace_back(survivors.size());
            std::iota(indices.begin(), indices.end(), 0);
        }
        const auto& indices = path_[depth_++];
        const auto before = survivors;
        for (std::size_t i = 0; i < indices.size(); ++i) survivors[i] = before[indices[i]];
    }

    bool next() {
        path_.resize(depth_);
        depth_ = 0;
        while (!path_.empty()) {
            auto& indices = path_.back();
            if (std::next_permutation(indices.begin(), indices.end())) return true;
            path_.pop_back();
        }
        return false;
    }
};

// Check whether a complete tape follows the bar rules for one choice
// of lowering orders. Work in ticks and hundredths of a unit. Orders
// collected at a point keep their own leg even if their lot disappears.
class AllowedTape {
    using Units = std::int64_t;
    using Price = pineforge::order_machine::Price;
    struct Lot {
        std::string id;
        int side;
        Units size, left;
        double entry;
        Words spent{};
    };
    struct BookLot {
        std::string id;
        Units units;
        Lot* lot;
    };
    struct Leg {
        Price::Kind kind;
        double level;
        Units units;
        int age;
        std::size_t zeroed = 0;
    };
    struct Order {
        const Call* call = nullptr;
        const Call* previous = nullptr;
        Lot* lot = nullptr;
        std::string key, target;
        int side = 0, bar = 0;
        Units plan = 0, made = 0, units = 0;
        std::vector<Leg> legs;
        bool asleep = false, fresh = false, taken = false, withdrawn = false;
        double start = omitted, peak = omitted;
        int since = 0, turn = 0;
    };
    struct Cover {
        const Call* call;
        bool waiting;
    };
    struct Due {
        Order* order;
        Leg leg;
        std::tuple<int, double, int> rank;
    };
    struct Mismatch {};

    const Program& p_;
    const Tape& tape_;
    Lowerings& choices_;
    Words seen_;
    std::deque<Lot> lots_;
    std::deque<Order> orders_;
    std::vector<Order*> active_;
    std::vector<BookLot> book_;
    std::vector<Cover> cover_;
    std::vector<Due> later_;
    int bar_ = 0, age_ = 0, turn_ = 0;
    std::size_t filled_ = 0;
    Units position_ = 0;
    double here_ = 0;
    bool vertex_ = true;

    template<class T, class Predicate>
    static bool erase(std::vector<T>& list, Predicate matches) {
        const auto end = std::remove_if(list.begin(), list.end(), matches);
        if (end == list.end()) return false;
        list.erase(end, list.end());
        return true;
    }

    static bool same(double a, double b) {
        return a == b || (std::isnan(a) && std::isnan(b));
    }
    static Units size(const Call& c, Units have) {
        if (std::isfinite(c.qty)) return std::llround(c.qty / step);
        if (std::isfinite(c.percent)) return have * static_cast<int>(c.percent) / 100;
        return have;
    }
    static std::string key(const Call& c) {
        return c.kind == Kind::Close ? close_key(c.site - 1) : c.id;
    }
    static std::string scope(const Call& c) {
        return c.kind == Kind::Close ? c.id : c.from;
    }
    static bool close(const Call& c) {
        return c.kind == Kind::Close || c.kind == Kind::CloseAll;
    }
    static Price::Kind kind(const Call& c) {
        if (std::isfinite(c.limit))
            return std::isfinite(c.stop) ? Price::StopLimit : Price::Limit;
        return std::isfinite(c.stop) ? Price::Stop : Price::Market;
    }
    static bool grouped(const Call& c) {
        return c.group_kind && (c.kind == Kind::Exit || kind(c) != Price::Market);
    }
    static bool same_group(const Call& a, const Call& b) {
        if (!grouped(a) || !grouped(b)) return !grouped(a) && !grouped(b);
        return a.group_kind == b.group_kind && a.group == b.group;
    }

    std::vector<Lot*> lots(const std::string& id = {}) {
        std::vector<Lot*> result;
        for (auto& lot : lots_)
            if (lot.left && (id.empty() || lot.id == id)) result.push_back(&lot);
        std::stable_sort(result.begin(), result.end(), [&](Lot* a, Lot* b) {
            return order_words::lot_rank(a->id, seen_) < order_words::lot_rank(b->id, seen_);
        });
        return result;
    }
    void reset_book() {
        book_.clear();
        for (auto& lot : lots_)
            if (lot.left) book_.push_back({lot.id, lot.side * lot.left, &lot});
    }
    Units projected() const {
        Units sum = 0;
        for (const auto& item : book_) sum += item.units;
        return sum;
    }
    void sleep(Lot* lot) {
        for (auto* x : active_) if (x->lot == lot) x->asleep = true;
    }
    void project(const std::string& id, Units change, bool by_id,
                 Lot* own = nullptr, bool birth = false) {
        for (bool first : {true, false}) {
            for (auto& item : book_) {
                const bool target = own ? item.lot == own : by_id && item.id == id;
                if (target != first || item.units * change >= 0) continue;
                const auto cut = std::min(std::abs(item.units), std::abs(change));
                const auto delta = change < 0 ? -cut : cut;
                item.units += delta;
                change -= delta;
                if (item.lot && !(birth && item.lot == own)) sleep(item.lot);
            }
        }
        erase(book_, [](const BookLot& item) { return !item.units; });
        if (change) book_.push_back({id, change, nullptr});
    }

    Order* standing(const std::string& id) {
        for (auto* o : active_) if (!o->lot && o->key == id) return o;
        return nullptr;
    }
    void withdraw(const Call& c) {
        erase(active_, [&](Order* o) { return !o->lot && same_group(*o->call, c); });
    }
    void place(const Call& c, int side, Units qty) {
        const auto id = key(c);
        auto target = close(c) ? scope(c) : id;
        auto* old = standing(id);
        const bool market = kind(c) == Price::Market;
        const bool repeat = old && old->call->kind == c.kind && same_group(*old->call, c);
        const bool correction = repeat && old->bar == bar_ && market &&
            kind(*old->call) == Price::Market && old->call->group == c.group;
        if (c.kind == Kind::Entry) {
            qty += std::max<Units>(0, -side * projected());
            if (!correction && side * projected() > 0 &&
                static_cast<int>(book_.size()) >= p_.config.pyramiding) qty = 0;
        }
        if (market && qty) {
            project(target, correction ? qty - old->units : side * qty, close(c));
            if (correction) target = old->target;
        }
        if (repeat && qty && old->units == qty && same(old->call->limit, c.limit) &&
            same(old->call->stop, c.stop)) {
            old->call = &c;
            old->side = side;
            old->target = target;
            old->bar = bar_;
            return;
        }
        if (old) {
            if (grouped(*old->call) && old->call->group_kind == 1 &&
                !(qty && repeat && kind(*old->call) == kind(c))) withdraw(*old->call);
            else erase(active_, [old](Order* o) { return o == old; });
        }
        if (!qty) return;
        auto& o = orders_.emplace_back();
        o.call = &c;
        o.key = id;
        o.target = target;
        o.side = side;
        o.units = qty;
        o.bar = bar_;
        const auto leg = kind(c) == Price::StopLimit ? Price::Stop : kind(c);
        const auto price = leg == Price::Limit ? c.limit : c.stop;
        o.legs.push_back({leg, std::round(price * scale), qty, ++age_});
        active_.push_back(&o);
    }

    void send(const Call& c) {
        if (c.kind == Kind::Entry || c.kind == Kind::Order)
            return place(c, c.buy ? 1 : -1, size(c, 0));
        if (c.kind == Kind::Cancel || c.kind == Kind::CancelAll) {
            const bool all = c.kind == Kind::CancelAll;
            const auto* old = standing(c.id);
            if (old && grouped(*old->call) && old->call->group_kind == 1) withdraw(*old->call);
            erase(active_, [&](Order* o) { return all || o->key == c.id; });
            const bool removed = erase(cover_, [&](const Cover& x) {
                return all || key(*x.call) == c.id;
            });
            for (auto* lot : lots()) review(lot);
            if (all || old || removed) reset_book();
            return;
        }
        const auto from = scope(c);
        const auto mine = lots(from);
        if (close(c)) {
            if (mine.empty()) return;
            Units have = 0;
            for (auto* lot : mine) {
                sleep(lot);
                have += lot->left;
            }
            if (!p_.config.close_entries_rule_any) {
                const int side = mine.front()->side;
                const auto qty = std::min({size(c, have), have, side * projected()});
                if (qty > 0 && book_.size() >= mine.size()) place(c, -side, qty);
                return;
            }
        }
        if (mine.empty() && std::none_of(active_.begin(), active_.end(), [&](Order* o) {
                return !o->lot && !close(*o->call) && (from.empty() || o->key == from);
            })) return;
        const auto id = key(c);
        const auto old = std::find_if(cover_.begin(), cover_.end(), [&](const Cover& x) {
            return key(*x.call) == id && scope(*x.call) == from;
        });
        if (old == cover_.end()) cover_.push_back({&c, mine.empty()});
        else *old = {&c, mine.empty()};
        for (auto* lot : mine)
            if (std::find(lot->spent.begin(), lot->spent.end(), id) == lot->spent.end())
                attach(c, lot, false);
    }

    void attach(const Call& c, Lot* lot, bool birth) {
        const auto id = key(c);
        Order* exit = nullptr;
        if (!birth)
            for (auto* x : active_)
                if (x->lot == lot && x->key == id) { exit = x; break; }
        if (!exit) {
            exit = &orders_.emplace_back();
            exit->key = id;
            exit->lot = lot;
            exit->side = -lot->side;
            auto where = active_.end();
            if (!birth && close(c))
                where = std::find_if(active_.begin(), active_.end(), [&](Order* x) {
                    return x->lot == lot && !close(*x->call);
                });
            active_.insert(where, exit);
        }
        exit->call = &c;
        exit->plan = size(c, lot->size);
        review(lot, exit, birth);
        if (birth) collect(exit, false, later_);
    }

    void review(Lot* lot, Order* called = nullptr, bool birth = false) {
        auto left = lot->left;
        for (auto* x : active_) {
            if (x->lot != lot) continue;
            const auto claim = std::min(x->plan, left);
            left -= claim;
            if (birth && x != called) continue;
            const auto units = std::min(claim, std::max<Units>(0, projected() * lot->side));
            const auto old = x->units;
            const bool market = close(*x->call);
            const bool fresh = x->asleep || (market && (x == called || !old));
            bool changed = x->made != claim;
            if (!market && x->made == units)
                changed = std::isfinite(x->start) && bool(x->since) != bool(claim);
            if (!fresh && x != called && !changed) continue;
            x->fresh |= fresh;
            make(*x, units, claim, x == called);
            if (market && units) {
                project(x->key, fresh ? x->side * units : units - old, false, lot, birth);
                x->asleep = false;
            }
        }
    }

    static double nearer(double price, double other, int direction) {
        if (!std::isfinite(price) || direction * (other - price) < 0) return other;
        return price;
    }

    void make(Order& x, Units units, Units claim, bool repeated) {
        const auto& c = *x.call;
        const auto* old = x.previous;
        const auto side = x.lot->side;
        const auto level = [&](double absolute, double distance, int direction) {
            return nearer(absolute * scale, x.lot->entry + direction * distance, direction);
        };
        const auto start = level(c.trail_price, c.trail_points, side);
        const bool trail = std::isfinite(start);
        const bool same_start = old && same(c.trail_price, old->trail_price) &&
                                same(c.trail_points, old->trail_points);
        if (!same_start || !x.since || !claim) {
            x.peak = omitted;
            x.since = trail && claim ? ++age_ : 0;
        }
        x.start = trail ? side * std::ceil(side * start - 1e-4) : omitted;
        const bool group = old && same_group(c, *old);
        const bool keep = repeated && !x.asleep && group && old->name == c.name && x.made == units;
        std::vector<Leg> legs;
        const auto add = [&](Price::Kind kind, double price) {
            const auto last = std::find_if(x.legs.begin(), x.legs.end(),
                                            [&](const Leg& leg) { return leg.kind == kind; });
            if (last != x.legs.end()) {
                // The cut of this same fill cannot restore a zeroed leg.
                const bool zeroed = !repeated && !x.asleep && filled_ && last->zeroed == filled_;
                const bool moved = !same(price, last->level) ||
                    (kind == Price::Stop && (!same_start || !same(c.offset, old->offset)));
                if (zeroed || (!moved && !x.asleep && group && (keep || last->units == units))) {
                    legs.push_back(*last);
                    return;
                }
            }
            legs.push_back({kind, price, units, ++age_});
        };
        if (close(c)) add(Price::Market, omitted);
        const auto limit = level(c.limit, c.profit, side);
        if (std::isfinite(limit)) add(Price::Limit, std::round(limit));
        const auto fixed = level(c.stop, c.loss, -side);
        if (trail || std::isfinite(fixed)) {
            const auto stop = nearer(fixed, x.peak + x.side * c.offset, -side);
            add(Price::Stop, std::round(stop));
        }
        x.legs = std::move(legs);
        x.units = 0;
        for (const auto& leg : x.legs) x.units = std::max(x.units, leg.units);
        x.previous = &c;
        x.made = units;
        x.asleep = false;
        x.turn = turn_;
        if (repeated || vertex_) advance(x, false);
    }

    bool advance(Order& x, bool all) {
        if (!x.since) return false;
        if (x.peak == here_) {
            // A raw quote and a best price stored as tick * count can
            // differ by the last bit, but only at a look by all trails.
            if (!all || x.side * (here_ / scale - here_ * tick) >= 0) return false;
        } else if (x.side * (here_ - (std::isfinite(x.peak) ? x.peak : x.start)) > 0) {
            return false;
        }
        x.peak = here_;
        review(x.lot, &x);
        return true;
    }

    bool trails() {
        std::vector<Order*> watching;
        bool look = vertex_;
        for (auto* x : active_) {
            if (!x->since) continue;
            watching.push_back(x);
            if (std::isnan(x->peak) && x->start == here_) look = true;
        }
        if (!look) return false;
        std::sort(watching.begin(), watching.end(), [](Order* a, Order* b) {
            return a->since < b->since;
        });
        ++turn_;
        bool moved = false;
        for (auto* x : watching)
            if (vertex_ || x->turn != turn_ || std::isnan(x->peak)) moved |= advance(*x, true);
        return moved;
    }

    void group_fill(const Order& filled, Units qty) {
        const auto& c = *filled.call;
        if (!grouped(c)) return;
        std::vector<Order*> survivors;
        for (auto* o : active_) {
            if (o->asleep || !o->units || !same_group(c, *o->call)) continue;
            const bool gone = c.group_kind == 1 || o->side != filled.side;
            if (gone && o->taken) o->withdrawn = true;
            const auto cut = gone ? o->units : std::min(qty, o->units);
            for (auto& leg : o->legs) {
                if (leg.units && leg.units <= cut) leg.zeroed = filled_;
                leg.units -= std::min(cut, leg.units);
            }
            o->units -= cut;
            if (o->units) survivors.push_back(o);
        }
        erase(active_, [](Order* o) { return !o->lot && !o->units; });
        // Only members actually lowered together can exchange places.
        // All the prices of one member move together.
        choices_.order(survivors);
        for (auto* o : survivors) {
            for (auto& leg : o->legs) {
                if (!o->lot && kind(*o->call) == Price::StopLimit) {
                    leg.kind = Price::Stop;
                    leg.level = std::round(o->call->stop * scale);
                }
                leg.age = ++age_;
            }
        }
    }

    void open(const Order& o, Units rest) {
        if (std::find(seen_.begin(), seen_.end(), o.key) == seen_.end()) seen_.push_back(o.key);
        lots_.push_back({o.key, o.side, rest, rest, here_});
        reset_book();
        // Named claims before global ones; within each, closes first.
        for (bool named : {true, false}) {
            for (bool market : {true, false}) {
                for (auto& cover : cover_) {
                    const auto& c = *cover.call;
                    const auto from = scope(c);
                    if ((named ? from != o.key : !from.empty()) || close(c) != market) continue;
                    cover.waiting = false;
                    attach(c, &lots_.back(), true);
                }
            }
        }
    }

    void fill(const Due& due) {
        const auto& o = *due.order;
        const auto qty = due.leg.units;
        const auto type = !o.lot && kind(*o.call) == Price::StopLimit ? "sl" :
                          order_words::kind(due.leg.kind);
        const Fill row{bar_, o.call->name, o.side * qty * step, here_, type};
        if (filled_ == tape_.fills.size() || !(row == tape_.fills[filled_])) throw Mismatch{};
        ++filled_;
        const bool standing = erase(active_, [&](Order* x) { return x == &o; });
        const bool own_live = standing && o.units && !o.asleep && !o.fresh;
        group_fill(o, qty);

        auto rest = qty;
        std::vector<Lot*> hit;
        for (bool first : {true, false}) {
            for (auto& lot : lots_) {
                const bool target = o.lot ? o.lot == &lot : close(*o.call) && lot.id == o.target;
                if (target != first || lot.side == o.side || !lot.left || !rest) continue;
                const auto cut = std::min(lot.left, rest);
                lot.left -= cut;
                rest -= cut;
                hit.push_back(&lot);
                if (!lot.left)
                    erase(cover_, [&](const Cover& x) { return scope(*x.call) == lot.id; });
            }
        }
        for (auto* lot : hit) {
            if (o.lot) lot->spent.push_back(o.key);
            erase(active_, [&](Order* x) {
                return x->lot == lot && (!lot->left || (o.lot && lot != o.lot && x->key == o.key));
            });
            if (lot->left && (lot != o.lot || !own_live)) review(lot);
        }
        const auto prior = position_;
        position_ += o.side * qty;
        if (prior && (!position_ || (position_ > 0) != (prior > 0)))
            erase(cover_, [](const Cover& x) { return !x.waiting; });
        if (rest) open(o, rest);
    }

    static bool earlier(const Due& a, const Due& b) { return a.rank < b.rank; }

    void collect(Order* o, bool limits, std::vector<Due>& pool) {
        if (o->taken || o->asleep) return;
        std::optional<Due> best;
        const bool sell = o->side < 0;
        for (const auto& leg : o->legs) {
            if (!leg.units) continue;
            const bool limit = leg.kind == Price::Limit;
            const bool market = leg.kind == Price::Market;
            if (!o->lot && kind(*o->call) == Price::StopLimit && !limit) continue;
            const auto distance = market ? 0 : o->side * (here_ - leg.level) * (limit ? -1 : 1);
            if (!(distance >= 0)) continue;
            const int rank = limit ? 4 + sell : market ? 2 * sell : 1 + 2 * sell;
            Due due{o, leg, {rank, distance, leg.age}};
            if (!best || earlier(due, *best)) best = due;
        }
        if (!best || (best->leg.kind == Price::Limit) != limits) return;
        pool.push_back(*best);
        if (!limits) {
            o->taken = true;
            o->fresh = false;
        }
    }

    void drain() {
        std::vector<Due> turn;
        for (;;) {
            for (auto* o : active_) {
                if (!o->lot && kind(*o->call) == Price::StopLimit) {
                    auto& leg = o->legs.front();
                    if (leg.kind == Price::Stop && o->side * (here_ - leg.level) >= 0)
                        leg = {Price::Limit, std::round(o->call->limit * scale), leg.units, ++age_};
                }
                collect(o, false, later_);
            }
            std::sort(later_.begin(), later_.end(), earlier);
            turn.insert(turn.end(), later_.begin(), later_.end());
            later_.clear();
            if (turn.empty()) {
                for (auto* o : active_) collect(o, true, turn);
                if (turn.empty()) return;
                const auto next = *std::min_element(turn.begin(), turn.end(), earlier);
                turn.clear();
                next.order->fresh = false;
                fill(next);
                continue;
            }
            // Finish the entire side with the quantities collected.
            // Only withdrawal can prevent one of these executions.
            const bool buys = std::any_of(turn.begin(), turn.end(),
                                          [](const Due& d) { return d.order->side > 0; });
            const auto end = std::stable_partition(turn.begin(), turn.end(), [&](const Due& d) {
                return (d.order->side > 0) == buys;
            });
            for (auto it = turn.begin(); it != end; ++it) {
                it->order->taken = false;
                if (!it->order->withdrawn) fill(*it);
            }
            turn.erase(turn.begin(), end);
        }
    }

    void point(double price, bool vertex) {
        here_ = price;
        vertex_ = vertex;
        drain();
        if (trails()) drain();
    }
    void move(double end) {
        do {
            auto next = end;
            const auto consider = [&](double level) {
                if ((here_ < level && level < next) || (next < level && level < here_))
                    next = level;
            };
            for (auto* o : active_) {
                if (o->since && std::isnan(o->peak)) consider(o->start);
                if (!o->asleep)
                    for (const auto& leg : o->legs) if (leg.units) consider(leg.level);
            }
            point(next, next == end);
        } while (here_ != end);
    }

    bool matches() {
        try {
            for (; bar_ < bar_count; ++bar_) {
                const auto i = p_.start + bar_;
                const auto& b = p_.bars[i];
                const bool low_first = b.open - b.low <= b.high - b.open;
                point(std::round(b.open * scale), true);
                move(std::round((low_first ? b.low : b.high) * scale));
                move(std::round((low_first ? b.high : b.low) * scale));
                move(std::round(b.close * scale));
                reset_book();
                for (const auto& call : p_.script[i]) send(call);
                trails();
                if (p_.config.process_orders_on_close) point(here_, true);
            }
            return filled_ == tape_.fills.size() && std::abs(position_ * step - tape_.position) < 1e-9;
        } catch (const Mismatch&) {
            return false;
        }
    }

    AllowedTape(const Program& p, const Tape& tape, Lowerings& choices)
        : p_(p), tape_(tape), choices_(choices) {
        for (std::size_t i = 0; i < p.start; i += 2) seen_.push_back(p.script[i].front().id);
    }

public:
    static bool accepts(const Program& p, const Tape& tape) {
        Lowerings choices;
        do {
            if (AllowedTape(p, tape, choices).matches()) return true;
        } while (choices.next());
        return false;
    }
};

Difference compare(const Program& p, FillPlayer& host, const Tape& expected) {
    const auto actual = host.result();
    if (expected.matches(actual)) return {};
    if (expected.either && AllowedTape::accepts(p, expected) && AllowedTape::accepts(p, actual))
        return {};
    return {"fills", expected.text(), actual.text()};
}

struct Fills {
    using Host = FillPlayer;
    static constexpr const char* header = "a whole-bar header";

    static unsigned columns(const std::string& line) {
        const std::string prefix =
            "set\ttest\tn\tcap\tclose rule\tids before\tcalls\tbars\tfills\tposition at the end"
            "\tnote\tdecides";
        if (line == prefix) return 12;
        if (line == prefix + "\torders trade") return 13;
        return 0;
    }
    static Program program(const Words& row) { return read_program(row); }
    static Tape recording(const Program&, const Words& row) { return read_tape(row); }
};
} // namespace

int main() {
    return order_link_replay::replay<Fills>(tables, "PINEFORGE_ORDER_PROGRAMS_NEWER");
}
