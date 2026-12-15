// SPDX-License-Identifier: Apache-2.0
// Recorded on TradingView: whole bars, with each execution in order.
#include "order_link_replay.hpp"

#include <deque>
#include <numeric>
#include <optional>
#include <tuple>

namespace {
using namespace order_link_replay;
namespace machine = pineforge::order_machine;

const Table tables[] = {
#include "order_link_newer.inc"
#include "order_link_magnified.inc"
#include "order_link_lim_a.inc"
#include "order_link_lim_b.inc"
#include "order_link_lim_c.inc"
#include "order_link_lim_d.inc"
#include "order_link_lim_e.inc"
};

constexpr int bar_count = 10;
constexpr std::int64_t chart_interval = 30 * 60'000;
constexpr std::int64_t lower_interval = 5 * 60'000;
constexpr std::size_t inputs_per_setup_bar = chart_interval / lower_interval;

// Chart tables give thousandths of a point. Account tables give tick
// counts, except for raw quotes which are already in points. Keep the
// chart's decimal division: the raw prices decide the nearer extreme.
struct Quote {
    double points, divisor;
    double operator()(double n) const { return n * points / divisor; }
};

// Distances, including the offset behind a trail, remain tick counts.
void prices(Call& call, const std::string& text, Quote quote) {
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
        if (key == "lim") set(call.limit, quote(n));
        else if (key == "stp") set(call.stop, quote(n));
        else if (exit && key == "profit") set(call.profit, n);
        else if (exit && key == "loss") set(call.loss, n);
        else if (exit && key == "start") set(call.trail_price, quote(n));
        else if (exit && key == "start_ticks") set(call.trail_points, n);
        else if (exit && key == "offset") set(call.offset, n);
        else invalid("price or distance", term);
    }
    const bool trail = std::isfinite(call.trail_price) || std::isfinite(call.trail_points);
    if (trail != std::isfinite(call.offset)) invalid("trail start and offset", text);
}

Bar read_bar(const std::string& text, std::int64_t time, Quote price) {
    const auto b = split(text, ',');
    if (b.size() != 4) invalid("open,high,low,close", text);
    const auto quote = [&](int j) { return price(number<double>(b[j])); };
    return {quote(0), quote(1), quote(2), quote(3), 1, time};
}

struct ChartProgram : AccountProgram {
    std::vector<std::vector<Calls>> calculations;
    std::size_t first_calculation = 1;
    // The chart recorder samples a window; the account recorder samples
    // every calculation, starting at the first closing list.
    std::size_t first_sample = 0, past_samples = 0;
    Words clearing;

    bool records(int bar, const std::string& name) const {
        const auto index = static_cast<std::size_t>(bar);
        if (first_sample && index >= past_samples) return false;
        if (index + 1 != calculations.size()) return true;
        return std::find(clearing.begin(), clearing.end(), name) == clearing.end();
    }

    double units(std::int64_t steps) const {
        return static_cast<double>(steps * pineforge::order_action::decimal_amount(quantity_step));
    }

    const Calls& list(std::size_t bar, std::size_t calculation) const {
        static const Calls empty;
        const auto& lists = calculations[bar];
        if (first_sample && bar == 8) return lists.front();
        return calculation <= lists.size() ? lists[calculation - 1] : empty;
    }
};

Calls read_calls(Reader& reader, const std::string& list, Quote price) {
    const auto quote = [&](Call& c, const std::string& text) { prices(c, text, price); };
    Calls calls;
    std::istringstream input(list);
    std::string token;
    while (input >> token) {
        if (token == "-") continue;
        const auto at = token.find('=');
        if (!at || at == std::string::npos) invalid("name=call", token);
        calls.push_back(reader.parse(token.substr(at + 1), token.substr(0, at), quote, true));
    }
    return calls;
}

ChartProgram read_program(const Row& row) {
    const auto& rule = row["close rule"];
    const auto when = row.has("orders trade") ? row["orders trade"] : "next open";
    if (rule != "FIFO" && rule != "ANY") throw NotPlayed("unknown close rule: " + rule);
    if (when != "next open" && when != "close") throw NotPlayed("unknown fill time: " + when);
    ChartProgram p;
    p.config.initial_capital = 1e12;
    p.config.pyramiding = number<int>(row["cap"]);
    p.config.close_entries_rule_any = rule == "ANY";
    p.config.process_orders_on_close = when == "close";
    if (row.has("required ticks"))
        p.config.backtest_fill_limits_assumption = number<int>(row["required ticks"]);
    const auto lists = split(row["calls"], '|');
    const auto bars = words(row["bars"]);
    if (bars.empty() || lists.size() != bars.size()) invalid("one call list per bar", row["calls"]);
    const auto& ids = row["ids before"];
    if (row.has("account")) {
        const auto settings = p.account(row["account"]);
        if (settings.count("call")) p.next_call = number<machine::Ticket>(settings.at("call"));
        if (settings.size() != 8 + settings.count("call"))
            invalid("eight account fields and optional call", row["account"]);
        p.before(ids, row["lots before"]);
        const auto& after = row["after fills"];
        if (after != "yes" && after != "no") invalid("yes or no", after);
        p.config.calc_on_order_fills = after == "yes";
        p.past_samples = bars.size();
    } else {
        if (bars.size() != bar_count) invalid("ten bars", row["bars"]);
        if (row.has("positions")) {
            p.before(ids, "-");
            p.config.calc_on_order_fills = true;
            p.first_sample = 3;
            p.past_samples = 9;
        } else {
            for (auto id : words(ids)) {
                if (id.empty()) invalid("earlier id", ids);
                // In strategy.close_0 the underscore is part of the id.
                const auto end = std::min(id.size(), id.find("strategy.close_"));
                std::replace(id.begin(), id.begin() + end, '_', ' ');
                p.remember(id);
            }
        }
    }
    p.start = p.script.size();
    const auto raw = row.has("raw bars") ? words(row["raw bars"]) : Words{};
    if (!raw.empty() && raw.size() != bars.size()) invalid("one raw quote per bar", row["raw bars"]);
    const bool magnified = row["bars"].find('/') != std::string::npos;
    const auto spacing = magnified ? chart_interval : interval;
    const Quote price = row.has("account") ? Quote{p.price_tick, 1} : Quote{1, 1000};
    Reader reader{};
    for (std::size_t i = 0; i < bars.size(); ++i) {
        auto time = 1'735'689'600'000LL + static_cast<std::int64_t>(i) * spacing;
        if (!magnified) {
            const bool quoted = !raw.empty() && raw[i] != "?" && raw[i] != "-";
            p.bars.push_back(quoted ? read_bar(raw[i], time, {1, 1})
                                    : read_bar(bars[i], time, price));
        } else {
            const auto first = p.lower.size();
            for (const auto& part : split(bars[i], '/')) {
                p.lower.push_back(read_bar(part, time, price));
                time += lower_interval;
            }
            auto& chart = p.bars.emplace_back(p.lower[first]);
            for (auto j = first + 1; j < p.lower.size(); ++j) {
                chart.high = std::max(chart.high, p.lower[j].high);
                chart.low = std::min(chart.low, p.lower[j].low);
                chart.close = p.lower[j].close;
                chart.volume += p.lower[j].volume;
            }
        }
        auto& closing = p.script.emplace_back();
        auto& rounds = p.calculations.emplace_back();
        if (!p.past_samples || (p.first_sample && i <= p.first_sample)) {
            closing = read_calls(reader, lists[i], price);
        } else {
            const auto parts = split(lists[i], ';');
            // Earlier slots of the first bar belong to the preceding program.
            if (!i) p.first_calculation = parts.size();
            for (std::size_t k = 0; k < parts.size(); ++k)
                rounds.push_back(!i && k + 1 < parts.size() ? Calls{} : read_calls(reader, parts[k], price));
            // In the last list after cancellation the recorder uses
            // single letters for markers, not bar.calculation.call.
            if (i + 1 == bars.size() && i && !p.first_sample) {
                const auto& previous = p.calculations[i - 1].back();
                if (!previous.empty() && previous.back().kind == Kind::CancelAll)
                    for (const auto& call : rounds.back())
                        if (call.name.size() == 1) p.clearing.push_back(call.name);
            }
        }
    }
    p.prepend_setup(spacing);
    if (magnified) {
        // Give each flat setup bar a full set of smaller bars before the first recorded open.
        const auto setup = p.start * inputs_per_setup_bar;
        p.lower.insert(p.lower.begin(), setup, p.bars.front());
        for (std::size_t i = 0; i < setup; ++i)
            p.lower[i].timestamp += static_cast<std::int64_t>(i) * lower_interval;
    }
    return p;
}

struct Position {
    std::size_t bar, calculation;
    double units;

    bool operator==(const Position& other) const {
        return bar == other.bar && calculation == other.calculation && units == other.units;
    }
};

std::string describe(const Position& p) {
    return std::to_string(p.bar) + "." + std::to_string(p.calculation) + ":" + value(p.units);
}

class ChartPlayer final : public AccountPlayer {
    const ChartProgram& p_;

    void calculation(std::size_t index, const Bar& bar) override {
        AccountPlayer::calculation(index, bar);
        if (index < p_.start) return;
        const auto i = index - p_.start;
        const auto k = calculation_number() + (i ? 0 : p_.first_calculation - 1);
        if (i >= p_.first_sample && i < p_.past_samples) {
            const auto steps = std::llround(signed_position_size() / p_.quantity_step);
            positions.push_back({i, k, p_.units(steps)});
        }
        for (const auto& call : p_.list(i, k)) send(call);
    }

    const Calls& commands(std::size_t index) const override {
        static const Calls empty;
        return source::OrderLinkTest::active(link_).closing ? Player::commands(index) : empty;
    }

public:
    explicit ChartPlayer(const ChartProgram& p) : AccountPlayer(p), p_(p) {}
    std::vector<Position> positions;

    machine::Account starting_account() const {
        const auto& run = source::OrderLinkTest::active(link_);
        return {run.market, run.terms};
    }
};

struct Tape {
    std::vector<Fill> fills;
    double position = 0;
    bool either = false;
    std::vector<Position> positions{};
};

bool same_fill(const Fill& a, const Fill& b) {
    return a.bar == b.bar && a.name == b.name && a.units == b.units && a.ticks == b.ticks &&
           a.kind == b.kind;
}

Tape read_tape(const ChartProgram& p, const Row& row) {
    const auto& note = row["note"];
    if (note != "-" && note != "either order") invalid("note", note);
    Tape tape;
    tape.either = note == "either order";
    tape.fills = read_fills(row["fills"], static_cast<int>(p.calculations.size()));
    if (row.has("positions")) {
        for (const auto& token : words(row["positions"])) {
            const auto pair = split(token, ':');
            const auto when = split(pair.front(), '.');
            if (when.size() != 2 || pair.size() != 2) invalid("bar.calculation:units", token);
            tape.positions.push_back({number<std::size_t>(when[0]), number<std::size_t>(when[1]),
                                      signed_number(pair[1])});
        }
    } else {
        tape.position = signed_number(row["position at the end"]);
    }
    return tape;
}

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
// of lowering orders. Work in ticks and whole quantity steps. Orders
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
        machine::Ticket ticket = 0;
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
        double ceiling = std::numeric_limits<double>::infinity();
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

    const ChartProgram& p_;
    const Tape& tape_;
    Lowerings& choices_;
    machine::Account account_;
    const double scale;
    machine::Due margin_{};
    const Call forced_{Kind::Order, "Margin", {}};
    Words seen_;
    std::deque<Lot> lots_;
    std::deque<Order> orders_;
    std::vector<Order*> active_;
    std::vector<BookLot> book_;
    std::vector<Cover> cover_;
    std::vector<Due> later_;
    int bar_ = 0, age_ = 0, turn_ = 0;
    std::size_t filled_ = 0, sampled_ = 0, calculation_ = 0;
    bool traded_ = false, jump_ = false;
    Units position_ = 0;
    double here_ = 0;
    enum class Visit { Jump, OnTheWay, End };
    Visit visit_ = Visit::Jump;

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
    Units size(const Call& c, Units have) const {
        if (std::isfinite(c.qty))
            return pineforge::order_action::whole_steps(c.qty, p_.quantity_step).value();
        if (std::isfinite(c.percent))
            return std::max<Units>(1, have * static_cast<int>(c.percent) / 100);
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
        const auto rank = [&](const std::string& name) {
            const auto younger = std::find(seen_.rbegin(), seen_.rend(), name) - seen_.rbegin();
            return order_words::lot_rank(name, seen_.size(), younger);
        };
        std::stable_sort(result.begin(), result.end(), [&](Lot* a, Lot* b) {
            return rank(a->id) < rank(b->id);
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
                if (target != first || !item.units || !change || (item.units > 0) == (change > 0))
                    continue;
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
        double ceiling = std::numeric_limits<double>::infinity();
        if (!close(c)) {
            const bool entry = c.kind == Kind::Entry;
            const auto own = qty;
            if (entry) qty += std::max<Units>(0, -side * projected());
            const Price price{kind(c), kind(c) == Price::Limit ? c.limit : c.stop, c.limit};
            const auto answer = account_.asked({entry, side > 0 ? machine::Side::Buy : machine::Side::Sell,
                                                own, qty, price, position_, here_ * p_.price_tick});
            if (answer.refused && repeat && kind(*old->call) == kind(c)) return;
            ceiling = answer.highest;
            qty = answer.units;
            if (entry && !correction && side * projected() > 0 &&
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
            old->ceiling = ceiling;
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
        o.ceiling = ceiling;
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
        if (repeated || visit_ != Visit::OnTheWay) advance(x, false);
    }

    bool advance(Order& x, bool all) {
        if (!x.since) return false;
        if (x.peak == here_) {
            // A raw quote and a best price stored as tick * count can
            // differ by the last bit, but only at a look by all trails.
            if (!all || x.side * (here_ / scale - here_ * p_.price_tick) >= 0) return false;
        } else if (x.side * (here_ - (std::isfinite(x.peak) ? x.peak : x.start)) > 0) {
            return false;
        }
        x.peak = here_;
        review(x.lot, &x);
        return true;
    }

    bool trails() {
        std::vector<Order*> watching;
        const bool vertex = visit_ != Visit::OnTheWay;
        bool look = vertex;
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
            if (vertex || x->turn != turn_ || std::isnan(x->peak)) moved |= advance(*x, true);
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

    void open(const Order& o, Units rest, double ticks) {
        if (std::find(seen_.begin(), seen_.end(), o.key) == seen_.end()) seen_.push_back(o.key);
        lots_.push_back({o.key, o.side, rest, rest, ticks, {}, lots_.size() + 1});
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

    double trigger(const Order& o, const Leg& leg) const {
        if (leg.kind != Price::Limit) return leg.level;
        return leg.level - o.side * p_.config.backtest_fill_limits_assumption;
    }

    void fill(const Due& due) {
        const auto& o = *due.order;
        const auto qty = due.leg.units;
        const auto type = !o.lot && kind(*o.call) == Price::StopLimit ? "sl" :
                          order_words::kind(due.leg.kind);
        const bool at_limit = due.leg.kind == Price::Limit && visit_ != Visit::Jump &&
                              here_ == trigger(o, due.leg);
        const auto slip = due.leg.kind == Price::Limit ? 0 : o.side * p_.config.slippage;
        const Fill row{bar_, o.call->name, p_.units(o.side * qty),
                       (at_limit ? due.leg.level : here_) + slip, type};
        const auto price = row.ticks * p_.price_tick;
        const bool standing = erase(active_, [&](Order* x) { return x == &o; });
        if (jump_ && price > o.ceiling) return;
        if (p_.records(bar_, o.call->name)) {
            if (filled_ == tape_.fills.size() || !same_fill(row, tape_.fills[filled_]))
                throw Mismatch{};
            ++filled_;
        }
        traded_ = true;
        const bool own_live = standing && o.units && !o.asleep && !o.fresh;
        group_fill(o, qty);

        auto rest = qty;
        std::vector<Lot*> hit;
        std::vector<machine::Taken> taken;
        for (bool first : {true, false}) {
            for (auto& lot : lots_) {
                const bool target = o.lot ? o.lot == &lot : close(*o.call) && lot.id == o.target;
                if (target != first || lot.side == o.side || !lot.left || !rest) continue;
                const auto cut = std::min(lot.left, rest);
                lot.left -= cut;
                rest -= cut;
                hit.push_back(&lot);
                taken.push_back({lot.ticket, cut});
                if (!lot.left)
                    erase(cover_, [&](const Cover& x) { return scope(*x.call) == lot.id; });
            }
        }
        if (!taken.empty()) {
            margin_ = account_.booked({taken.front().lot, o.side * (rest - qty), price, false,
                                       0, qty, std::move(taken)}, margin_.steps);
            if (margin_.sent) reset_book();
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
        if (rest) {
            open(o, rest, row.ticks);
            margin_ = account_.booked({lots_.back().ticket, o.side * rest, price, true, 0,
                                       qty, {}}, margin_.steps);
        }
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
            const auto distance = market ? 0 : o->side * (here_ - trigger(*o, leg)) * (limit ? -1 : 1);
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

    void drain(bool immediate = false) {
        std::vector<Due> turn;
        for (;;) {
            for (auto* o : active_) {
                if (immediate && !o->call->immediate) continue;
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
                for (auto* o : active_)
                    if (!immediate || o->call->immediate) collect(o, true, turn);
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

    void look() {
        margin_ = account_.look(here_ * p_.price_tick, std::min(margin_.steps, std::abs(position_)));
        if (!margin_.sent) return;
        reset_book();
        for (auto& lot : lots_) if (lot.left) sleep(&lot);
    }

    void liquidation(bool alone = false) {
        if (!margin_.steps) return;
        auto& order = orders_.emplace_back();
        order.call = &forced_;
        order.side = position_ > 0 ? -1 : 1;
        order.units = margin_.steps;
        order.ceiling = margin_.highest.value_or(order.ceiling);
        const Due due{&order, {Price::Market, omitted, order.units, ++age_},
                      {order.side > 0 ? 0 : 2, 0, age_}};
        margin_ = {};
        if (alone) fill(due);
        else later_.push_back(due);
    }

    void calculate(bool closing) {
        if (!closing && !(p_.config.calc_on_order_fills && traded_)) return;
        traded_ = false;
        const auto bar = static_cast<std::size_t>(bar_);
        ++calculation_;
        if (bar >= p_.first_sample && bar < p_.past_samples) {
            const Position reading{bar, calculation_, p_.units(position_)};
            if (sampled_ == tape_.positions.size() || !(tape_.positions[sampled_++] == reading))
                throw Mismatch{};
        }
        reset_book();
        for (const auto& call : p_.list(bar, calculation_)) send(call);
        if (closing)
            for (const auto& call : p_.script[p_.start + bar]) send(call);
    }

    void point(double price, Visit visit) {
        here_ = price;
        visit_ = visit;
        drain();
        if (trails()) drain();
        if (visit != Visit::OnTheWay) look();
    }
    void move(double end) {
        liquidation();
        drain();
        do {
            auto next = end;
            const auto consider = [&](double level) {
                if ((here_ < level && level < next) || (next < level && level < here_))
                    next = level;
            };
            for (auto* o : active_) {
                if (o->since && std::isnan(o->peak)) consider(o->start);
                if (!o->asleep)
                    for (const auto& leg : o->legs) if (leg.units) consider(trigger(*o, leg));
            }
            point(next, next == end ? Visit::End : Visit::OnTheWay);
        } while (here_ != end);
    }

    void walk(const Bar& b, bool last) {
        const bool low_first = b.open - b.low <= b.high - b.open;
        jump_ = true;
        liquidation();
        point(std::round(b.open * scale), Visit::Jump);
        jump_ = false;
        calculate(false);
        move(std::round((low_first ? b.low : b.high) * scale));
        calculate(false);
        move(std::round((low_first ? b.high : b.low) * scale));
        calculate(false);
        move(std::round(b.close * scale));
        calculate(last);
    }

    bool matches() {
        try {
            auto next = p_.start * inputs_per_setup_bar;
            for (; bar_ < static_cast<int>(p_.calculations.size()); ++bar_) {
                const auto i = p_.start + bar_;
                calculation_ = bar_ ? 0 : p_.first_calculation - 1;
                const auto end = p_.bars[i].timestamp + chart_interval;
                if (!bar_ && p_.past_samples && !p_.first_sample) {
                    while (next < p_.lower.size() && p_.lower[next].timestamp < end) ++next;
                    here_ = std::round(p_.bars[i].close * scale);
                    calculate(true);
                } else if (p_.lower.empty()) {
                    walk(p_.bars[i], true);
                } else {
                    while (next < p_.lower.size() && p_.lower[next].timestamp < end) {
                        const auto& part = p_.lower[next++];
                        walk(part, next == p_.lower.size() || p_.lower[next].timestamp >= end);
                    }
                }
                liquidation(true);
                drain(true);
                look();
                trails();
                if (p_.config.process_orders_on_close) {
                    liquidation();
                    point(here_, Visit::Jump);
                }
                traded_ = false;
            }
            return filled_ == tape_.fills.size() && sampled_ == tape_.positions.size() &&
                   (p_.past_samples || p_.units(position_) == tape_.position);
        } catch (const Mismatch&) {
            return false;
        }
    }

    AllowedTape(const ChartProgram& p, const Tape& tape, Lowerings& choices,
                const machine::Account& account)
        : p_(p), tape_(tape), choices_(choices), account_(account), scale(1 / p.price_tick),
          seen_(p.seen) {
        for (std::size_t i = 0; i < p.start; i += 2) seen_.push_back(p.script[i].front().id);
        auto money = account_.state();
        for (const auto& lot : p.held) {
            const auto size = std::abs(lot.steps);
            lots_.push_back({lot.id, lot.steps > 0 ? 1 : -1, size, size,
                             std::round(lot.price * scale), {}, lots_.size() + 1});
            money.lots.push_back({lots_.back().ticket, lot.steps, lot.price, 0});
            position_ += lot.steps;
        }
        account_.restore(std::move(money));
    }

public:
    static bool accepts(const ChartProgram& p, const Tape& tape, const machine::Account& account) {
        Lowerings choices;
        do {
            if (AllowedTape(p, tape, choices, account).matches()) return true;
        } while (choices.next());
        return false;
    }
};

Difference compare(const ChartProgram& p, ChartPlayer& host, const Tape& expected, trade_print::Row& print) {
    Tape actual{host.fills(), host.live_position_size(), false, std::move(host.positions)};
    print.capture([&](auto& out) {
        out.played.fills = print_fills(actual.fills);
        out.played.end_position = actual.position;
        out.played.average = host.position_avg_price();
        out.played.trades.emplace();
        for (int i = static_cast<int>(p.history); i < host.report_trade_count(); ++i) {
            const auto t = host.get_report_trade(i);
            out.played.host_trade(t, label(t.entry_comment, t.entry_id),
                                  label(t.exit_comment, t.exit_id), t.open_at_end);
        }
    });
    // The chart recorder stops before the last bar. An account records
    // through the last calculation but omits its own clearing orders.
    auto& fills = actual.fills;
    fills.erase(std::remove_if(fills.begin(), fills.end(), [&](const Fill& f) {
        return !p.records(f.bar, f.name);
    }), fills.end());
    for (auto& fill : fills) {
        fill.ticks = std::round(fill.ticks);
        fill.units = p.units(std::llround(fill.units / p.quantity_step));
    }
    auto diff = first_fill(expected.fills, fills, "fill", same_fill);
    if (diff.column.empty()) {
        if (p.past_samples) return first_fill(expected.positions, actual.positions, "position");
        actual.position = p.units(std::llround(actual.position / p.quantity_step));
        if (expected.position == actual.position) return {};
        diff = {"position at the end", value(expected.position), value(actual.position)};
    }
    if (expected.either) {
        const auto account = host.starting_account();
        if (AllowedTape::accepts(p, expected, account) && AllowedTape::accepts(p, actual, account)) {
            print.capture([](auto& out) { out.reason = "alternate accepted"; });
            return {};
        }
    }
    return diff;
}

struct Fills {
    using Host = ChartPlayer;
    static constexpr auto test = "test_order_link_newer";
    static constexpr bool has_close_rule = true;
    struct Columns {
        const char* read(const Words& names) const {
            const Row header{names, names};
            if (!header.has("positions")) {
                static constexpr Header fixed{
                    "set\ttest\tn\tcap\tclose rule\tids before\tcalls\tbars\tfills\tposition at the end"
                    "\tnote\tdecides", "orders trade", "next open", "", "required ticks"};
                return fixed.read(names);
            }
            const auto require = [&](const std::string& field) {
                if (std::count(names.begin(), names.end(), field) != 1)
                    invalid("one column for " + field, order_words::join(names, "\t"));
            };
            for (const auto* field : {"set", "n", "cap", "close rule", "ids before",
                                      "calls", "bars", "fills", "note", "decides"})
                require(field);
            require("orders trade");
            require("positions");
            if (header.has("account"))
                for (const auto* field : {"after fills", "lots before", "raw bars"})
                    require(field);
            return nullptr;
        }
    };
    static constexpr Columns header{};
    static ChartProgram program(const Row& row) { return read_program(row); }
    static Tape recording(const ChartProgram& p, const Row& row) { return read_tape(p, row); }

    static void print_recording(trade_print::Record& out, const ChartProgram& p, const Row& row,
                                const Tape& expected) {
        out.recorded.fills = print_fills(expected.fills);
        out.recorded.end_position = expected.position;
        out.note = row["note"];
        out.tick = p.price_tick;
    }

    static void pair(Pairs& pairs, const Row& row, const std::string& verdict) {
        Words setup{row["cap"], row["ids before"], row["calls"], row["bars"]};
        setup.push_back(row.has("orders trade") ? row["orders trade"] : "next open");
        if (row.has("required ticks")) setup.push_back(row["required ticks"]);
        pairs.add(std::move(setup), row["close rule"], row, verdict);
    }
};

// Use the same stream reader as the embedded programs. Check its printed
// totals as well as the result, including a deliberate wrong reading.
const std::string account_columns =
    "n\tset\tcap\tclose rule\torders trade\tafter fills\taccount\tlots before\tids before\t"
    "calls\tbars\traw bars\tfills\tpositions\tnote\tdecides\n";

bool reads_as(const std::string& rows, const std::string& expected, bool equal = true,
              const std::string& columns = account_columns) {
    std::istringstream input(columns + rows);
    std::ostringstream output;
    auto* previous = std::cout.rdbuf(output.rdbuf());
    const bool result = table<Fills>(input, "sample", true);
    std::cout.rdbuf(previous);
    if (result == equal && output.str().find("sample: programs read " + expected + "\n") !=
                           std::string::npos) return true;
    std::cerr << "Expected " << expected << ", result " << equal << "; got result " << result
              << '\n' << output.str();
    return false;
}

const std::string terms =
    "capital=500;long=0.5;short=1;fee=percent 0;slippage=0;tick=1;step=1;point=1";
const std::string both_equal =
    "2, played 2, equal 2, different 0, not played 0, open 0, positions only 0";

// The rule was recorded; the prices here are our own.
bool chart_readings() {
    const std::string columns =
        "n\tset\tcap\tclose rule\torders trade\tids before\tcalls\tbars\tfills\tpositions\tnote\tdecides\n";
    const std::string setup =
        "\tplain\t2\tFIFO\tnext open\t-\t- | - | - | enter=order:U:buy:2:mkt | "
        "- ; leave=close_all! | - | - | again=order:U:buy:1:mkt | -=cancel_all | -\t"
        "51000,51000,51000,51000 52000,52000,52000,52000 53000,53000,53000,53000 "
        "54000,54000,54000,54000 55000,58000,54000,57000 56000,56000,56000,56000 "
        "57000,57000,57000,57000 58000,58000,58000,58000 59000,60000,58000,59000 "
        "61000,61000,61000,61000\t4:enter:+2@55000:mkt 4:leave:-2@57000:mkt "
        "8:again:+1@59000:mkt\t3.1:0 4.1:2 4.2:2 5.1:0 6.1:0 7.1:0 8.1:1";
    return reads_as("a" + setup + " 8.2:1\t-\t-\n" "b" + setup + "\t-\t-\n",
                    "2, played 2, equal 1, different 1, not played 0, open 0, positions only 1",
                    false, columns);
}

// The rule was recorded; the prices here are our own.
bool margin_readings() {
    const std::string setup =
        ";long=0.5;short=1;fee=unit 0;slippage=0;tick=1;step=1;point=1;call=17\t-\t-\t"
        "buy=order:L:buy:2:mkt | -\t100,100,100,100 68,68,68,68\t-\t0:buy:+2@100:mkt";
    return reads_as(
        "a\tcash\t2\tFIFO\tclose\tno\tcapital=105" + setup +
        " 1:Margin:-1@68:mkt\t0.1:0 1.1:1\t-\tfunds\n"
        "b\tcash\t2\tFIFO\tclose\tno\tcapital=145" + setup +
        "\t0.1:0 1.1:2\t-\tfunds\n"
        "c\tcash\t2\tFIFO\tclose\tno\t" + terms +
        "\t-\t-\t-=cancel_all | 1.1.1=order:L:buy:1:mkt\t36,36,36,36 38,38,38,38\t-\t"
        "1:1.1.1:+1@38:mkt\t0.1:0 1.1:0\t-\t-\n",
        "3, played 3, equal 3, different 0, not played 0, open 0, positions only 0");
}

// Two successive looks cut four units each. Check the issue counter
// independently of the public label shared by every fill.
bool successive_margin_numbers() {
    struct Replay final : AccountPlayer {
        using AccountPlayer::AccountPlayer;
        std::optional<std::size_t> rewind_at;
        machine::Ticket restart = 0;
        Words pending;
        Words pending_numbers;
        using AccountPlayer::applied_calls;
        using AccountPlayer::applied_numbers;
        using AccountPlayer::balances;

        void calculation(std::size_t index, const Bar& bar) override {
            AccountPlayer::calculation(index, bar);
            for (const auto& row : source_pending_view()) pending.emplace_back(row.id);
            link_.standing_orders([&](const source::OrderLink::StandingOrder& row) {
                if (row.family == source::PineOrderFamily::Margin)
                    pending_numbers.push_back(issued_number(row.place));
                return true;
            });
            if (index != rewind_at) return;
            auto& orders = source::OrderLinkTest::active(link_).machine;
            auto state = orders.snapshot();
            state.broker.margin_calls = restart;
            orders.restore(std::move(state));
        }
    };
    AccountProgram p;
    p.account("capital=1024;long=0.5;short=0.5;fee=unit 0;slippage=0;tick=1;step=1;point=1");
    // The first four cover two lots; the next four cover only the second.
    p.config.close_entries_rule_any = true;
    p.before("A,B", "A:-2@128,B:-14@128");
    p.bars = {point(128, interval), point(132, 2 * interval), point(146, 3 * interval)};
    p.script.resize(p.bars.size());
    const auto play = [&](machine::Ticket first, std::optional<std::size_t> at, machine::Ticket restart,
                          const std::string& expected_error) {
        p.next_call = first;
        Replay replay(p);
        replay.rewind_at = at;
        replay.restart = restart;
        replay.play();
        if (replay.trade_count() != 3 || replay.live_position_size() != -8) {
            std::cerr << "NOT COMPARED: trades " << replay.trade_count()
                      << "/3, position " << replay.live_position_size() << "/-8\n";
            return false;
        }
        std::string error;
        try {
            replay.fills();
        } catch (const NotPlayed& mismatch) {
            error = mismatch.what();
        }
        if (error != expected_error) {
            std::cerr << "FAIL: expected '" << expected_error << "', got '" << error << "'\n";
            return false;
        }
        if (!error.empty()) return true;
        const Words expected{"__margin_call__", "__margin_call__", "__margin_call__"};
        if (replay.applied_calls == expected && replay.balances == std::vector<double>{-14, -12, -8}
            && replay.applied_numbers() == Words{"Margin call 17", "Margin call 17", "Margin call 18"})
            return true;
        std::cerr << "FAIL: expected " << order_words::join(expected)
                  << " at -14, -12, -8; got " << order_words::join(replay.applied_calls) << " at";
        for (double balance : replay.balances) std::cerr << ' ' << balance;
        std::cerr << '\n';
        return false;
    };
    bool ok = play(17, std::nullopt, 0, "");
    ok &= play(0, 0, 7, "expected Margin call 0, got Margin call 7");
    ok &= play(0, 1, 0, "expected Margin call 1, got Margin call 0");

    // Cancel the call seen at the high. Only the new call at the low
    // can fill, but the cancelled one took a number too.
    AccountProgram cancel;
    cancel.account("capital=1800;long=1;short=1;fee=unit 0;slippage=0;tick=1;step=1;point=1");
    cancel.config.calc_on_order_fills = true;
    cancel.config.pyramiding = 2;
    cancel.bars = {point(100, interval), {100, 103, 96, 97, 1, 2 * interval}};
    cancel.script = {{{Kind::Order, "near", "near", {}, false, 10, omitted, 101},
                      {Kind::Order, "far", "far", {}, false, 10, omitted, 102}},
                     {{Kind::CancelAll, {}, {}}}};
    Replay cancelled(cancel);
    cancelled.play();
    const auto fills = cancelled.fills();
    if (fills.size() != 3 || cancelled.live_position_size() != -19) {
        std::cerr << "NOT COMPARED: fills " << fills.size() << "/3, position "
                  << cancelled.live_position_size() << "/-19\n";
        return false;
    }
    if (cancelled.pending != Words{"__margin_call__"} || cancelled.applied_calls != Words{"__margin_call__"}
        || cancelled.pending_numbers != Words{"Margin call 0"}
        || cancelled.applied_numbers() != Words{"Margin call 1"}) {
        std::cerr << "FAIL: pending " << order_words::join(cancelled.pending)
                  << "/__margin_call__, fills " << order_words::join(cancelled.applied_calls)
                  << "/__margin_call__, issues " << order_words::join(cancelled.pending_numbers)
                  << "/Margin call 0, " << order_words::join(cancelled.applied_numbers())
                  << "/Margin call 1\n";
        return false;
    }
    return ok;
}

// The rule was recorded; the prices here are our own.
bool carried_readings() {
    const std::string setup =
        "\tU:-2@44,V:-1@42\tV,U\t- ; cover=close:U:all:line1! | flat=close_all!\t"
        "41,41,41,41 39,39,39,39\t-\t0:cover:+2@41:mkt 1:flat:+1@39:mkt\t0.2:-3 1.1:";
    return reads_as(
        "a\tlots\t2\tANY\tnext open\tyes\t" + terms + setup + "-1\t-\tcut\n"
        "b\tlots\t2\tANY\tnext open\tyes\t" + terms + setup + "0\t-\tcut\n",
        "2, played 2, equal 1, different 1, not played 0, open 0, positions only 1\n"
        "sample decides cut: programs 2, equal 1, different 1", false);
}

// The rule was recorded; the prices here are our own.
bool raw_readings() {
    const std::string setup = "\tpath\t2\tFIFO\tnext open\tno\t" + terms +
        "\t-\t-\tup=order:U:buy:2:stp=83:cancel=P down=order:D:sell:2:stp=77:cancel=P | -\t"
        "80,80,80,80 80,83,77,80\t";
    return reads_as(
        "a" + setup + "? 80.25,83,77,80\t1:up:+2@83:stp\t0.1:0 1.1:2\t-\t-\n"
        "b" + setup + "-\t1:down:-2@77:stp\t0.1:0 1.1:-2\t-\t-\n", both_equal);
}

// The rule was recorded; the prices here are our own.
bool lowering_readings() {
    const std::string setup = "\tgroup\t3\tANY\tnext open\tno\t" + terms +
        "\tU:+1@31,V:+4@31,W:+4@31\tU,V,W\t"
        "first=exit:I:U:all:sell:lim=32:reduce=P left=exit:J:V:all:sell:lim=32:reduce=P "
        "right=exit:K:W:all:sell:lim=32:reduce=P | -\t31,31,31,31 32,32,32,32\t-\t"
        "1:first:-1@32:lim 1:";
    return reads_as(
        "a" + setup + "left:-3@32:lim\t0.1:9 1.1:5\teither order\t-\n"
        "b" + setup + "right:-3@32:lim\t0.1:9 1.1:5\teither order\t-\n"
        "c" + setup + "right:-2@32:lim\t0.1:9 1.1:5\teither order\t-\n",
        "3, played 3, equal 2, different 1, not played 0, open 0, positions only 0", false);
}

// The rule was recorded; the prices here are our own.
bool open_readings() {
    const std::string setup = "\tsteps\t2\tFIFO\tnext open\tyes\t" + terms +
        "\t-\t-\tin=order:U:buy:2:mkt | - ; out=close_all!\t"
        "53,53,53,53 54,57,52,55\t-\t1:in:+2@54:mkt 1:out:-2@55:mkt\t0.1:0 1.1:2 1.2:";
    return reads_as(
        "a" + setup + "2\t-\t-\n"
        "b" + setup + "0\topen\t-\n"
        "c\tsteps\t2\tFIFO\tnext open\tyes\t" + terms +
        "\t-\t-\tin=unknown | -\t53,53,53,53 54,57,52,55\t-\t-\t0.1:0 1.1:0\t-\t-\n",
        "3, played 1, equal 1, different 1, not played 1, open 1, positions only 0\n"
        "FAIL sample: 1 not compared exceeds ceiling 0\n"
        "table sample: 3 programs, 1 equal, 1 different, 1 not compared (open recording: 1)", false);
}
} // namespace

int main() {
    bool good = chart_readings();
    good &= margin_readings();
    good &= successive_margin_numbers();
    good &= carried_readings();
    good &= raw_readings();
    good &= lowering_readings();
    good &= open_readings();
    const int result = order_link_replay::replay<Fills>(tables, "PINEFORGE_ORDER_PROGRAMS_NEWER");
    return good ? result : 1;
}
